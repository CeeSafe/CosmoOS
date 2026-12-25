# The counter that a program reads itself

2026-12-24, branch `user-counter`. Backlog LX-46.

## Before and after

Before: on ARM64, a program that read the processor's own counter was ended by a SIGILL at the first
read. The Valkey database reads it as it starts, so its service never came up on ARM64.

After: the read works, as on Linux and as the same read always has on x86-64 (`rdtsc`).

## Cause

A program at EL0 may read `CNTVCT_EL0` and `CNTFRQ_EL0` when `CNTKCTL_EL1.EL0VCTEN` is set. Nothing set
it, so the read trapped, and the kernel has no such instruction to do for a program.

## What changed

- `arch_timer_start_tick` writes `CNTKCTL_EL1` on every CPU: programs may read the virtual counter and its
  rate. The physical counter and the timers stay the kernel's.
- `lxtimer`'s new part `counter` reads it 1,000 times, and holds its rate against the clock.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 passes in 246.1 s and ARM64 in 302.9 s, with
  `lxtimer: counter ok`. An earlier ARM64 boot had `mutex-wake-bench` 1.1 s over its 8 s budget while
  other work ran on the same machine; the repeat, alone, is the one named here.
- `make host-test` passes.
- `tools/user-counter-probe.py --old`: `lxtimer` is ended by signal 4 at its first read.
- `make test-ports` on ARM64, with the server packages of the next branch: `svc start valkey` brings the
  service up. It failed there before.
