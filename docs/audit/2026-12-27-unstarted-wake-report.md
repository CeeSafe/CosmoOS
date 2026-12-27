# A signal may come before a process starts

2026-12-27, branch `unstarted-wake`, on `container-view`. Backlog SMP-11.

## Before and after

Before: a signal to a process that was just being forked could stop the kernel: `assertion failed: cpu >= 0`
in `sched_wake`. After: the wake does nothing, and the new process sees the signal when it starts.

## The fault

A new process is in the process table, its thread in its list and it in its parent's group, before
`sched_enqueue_new` puts the thread on a processor's queue. In between, `t->cpu` is -1. Whoever finds the process
there and wakes its threads came to an assertion that every thread has a processor. A terminal's Ctrl+C or
`kill` for a group that forks at that moment is enough, on two processors or more, and it takes no privilege.

It showed once, in the whole boot of the branch for a container's limits: its test ends a control group whose processes
fork one after the other, 20 times. The kernel in `main` has the same lines.

## The fix

`sched_wake` returns false for a thread that is on no queue yet. What it was to be woken for is written before, under
the process's lock, and the thread looks at it as every running thread does (S37). `sched_reprioritize` has
treated such a thread this way from the start. The other two places with that assertion, a change of affinity and a
migration, are only reached for threads that have started.

## Tests

- The self-test `sched-wake-unstarted` wakes a thread that is made and not started, starts it, and sees it run.
- Whole boots with four CPUs under QEMU: x86-64 229.0 s, ARM64 275.0 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `tools/unstarted-wake-probe.py`: both processors boot and pass its self-test; with `--old` both stop with `assertion failed: cpu >= 0` in `sched_wake`.
- The analyser has nothing new to say on either architecture.

## Gaps

- A process that is ended before it starts runs until the first interrupt that finds it in user mode, a tick at most.
