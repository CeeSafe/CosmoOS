# A signal that every living thread blocks

2026-12-24, branch `dead-threads`. Backlog LX-25.

## Before and after

Before: a program blocks a signal in all its threads, to take it later, and is sent it.
When one of its threads had just ended, the program could be killed instead. It happened
to `lxtest` in one of CI's boots in November and in a boot here today: `lxtest: signal 12`.

After: the signal waits, as on Linux.

## Cause

A thread that ends wakes whoever waits for it, and is then on its process's list until the
reaper frees it. `signal.c` asks of a signal for the process whether any thread on that
list does not block it. The dead one, whose mask was from before, did not.

## What changed

- `leaving_locked` (`kernel/process/process.c`): a leaving thread blocks every signal from
  the moment it is counted out, under the lock that the question is asked under. If a
  signal of the process's was waiting that it could have taken, the other threads are
  woken to look: it may have been the one thread that was woken for it.
- `signal.c` asked the question in three places, in the same ten lines; it is one function.

## Validation

- `tools/dead-threads-probe.py` on both architectures: with a reaper that waits 20 ms,
  `lxtest` dies of signal 12 without the change and ends with 0 with it.
- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (214.6 s) and ARM64 (232.9 s). A first ARM64 boot failed one time budget,
  `epoll-close-bench` 8.7 s of its 8, while other machines and builds ran on the same
  computer; in the repeat it took 2.4 s.
- `make host-test`: pass.
- `check-docs`, and the C line count against `main` and v1.1.3: pass.
