# A chain of forks has one share of the CPU

2026-12-27, branch `fork-share`, on `main`. Backlog SMP-12; issue 757.

## Before and after

Before: processes that each fork the next and end kept every other ready thread of their priority from the CPU for as
long as they went on. With one CPU `make test` stood still in `lxcgroup`, whose test does that.

After: such a chain gets the time that one process gets. `make test` passes with one CPU, and CI boots that way too.

## The fault

At the fair level the thread with the least virtual time runs. A thread that slept is let in 5 ms before the queue's
minimum, so that it runs soon. A new thread was let in the same way: its virtual time was 0, which is always earlier.
It ran for a millisecond or two, forked, and ended, and its child began at the same place 5 ms before the minimum. The
minimum is the least of those that are there, and one of the chain always was, so it stood still as well. Whoever had
run already was behind them for good.

With several CPUs somebody else took the others over, which is why no boot in CI showed it. It takes no privilege.

What the issue saw besides follows from it. The thread that frees what has ended is one of those kept waiting, so 887
ended processes were still there; the next `clone` was refused, the chain ended by itself, and the test's loop, which had
no limit, waited for a count that nobody raised any more.

## The fix

A new thread begins where its creator is. `sched_lead` (`kernel/scheduler/lead.cee`) charges the creator for what it has
run up to that moment and says how far it is ahead of its queue's minimum; the new thread begins as far ahead of the
queue it goes to; `sched_enqueue_new` takes the two queues' locks, one after the other. A chain so goes forward in virtual time as one thread does, and is overtaken like one. A creator that
is behind the minimum, because it slept, keeps that for itself: its child begins at the minimum.

Linux does about the same, and puts a child one slice further back still. That is not done here: a program that is
started from a shell on a busy computer would come 10 ms later each time.

## Tests

- `sched-chain`: a thread that is always ready counts how many links of a chain of 200 run between two of its turns.
- `make test-smp1`: the whole boot with one CPU, a step in CI's `stress` part.
- `lxcgroup` gives up after 20 seconds where it waited for ever.
- Whole boots under QEMU, with one CPU: x86-64 199.9 s, ARM64 223.4 s; with four: x86-64 217.8 s, ARM64 275.6 s. They ran
  beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with
  the limits in the tree, which this does not change.
- `tools/fork-chain-probe.py`: with `--old` all 200 links run in one stretch on both architectures, and `sched-chain`
  fails; the boots above are the other half, with at most 15 and 12.
- The analyser has nothing new to say on either architecture.

## Gaps

- A process that has many children at a time still gets as many shares as it has children. A control group's
  `cpu.weight` or `cpu.max` is what limits that, as on Linux.
