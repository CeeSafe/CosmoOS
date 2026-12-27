# What a program asks of speculation

2026-12-25, branch `spec-control`, on `walk-root`. Backlog SEC-17.

## Before and after

Before: a program that keeps secrets beside somebody else's code could not ask the processor to stop running loads
ahead of older stores (Spectre v4): `prctl(PR_SET_SPECULATION_CTRL)` was `EINVAL`. On x86-64 that was open for every
program, whatever the processor offered.

After: a thread turns it off for itself, for good or until `exec`, and it can say that it needs no protection from
the other thread of its core.

## What changed

- `kernel/process/spec_control.cee`: the rules, `prctl`'s two calls, the two lines of `/proc/PID/status`.
- `kernel/arch/x86_64/spec.cee`: `SSBD` and `STIBP` in `IA32_SPEC_CTRL` for the thread that runs, `VIRT_SPEC_CTRL`
  where a hypervisor offers that; written only when two threads in a row differ.
- `kernel/arch/aarch64/spec.cee`: `PSTATE.SSBS`, where every core has it. It was 0 for every program and stays so
  for one that does not ask. The firmware's word (`SMCCC_ARCH_WORKAROUND_2`) is asked on each core; the boot log
  no longer calls a core open that its firmware keeps safe.
- `HWCAP_SSBS` on AArch64.

## A fault found on the way

On AArch64 a program may set `PSTATE.DIT`, so that the time its arithmetic takes tells nothing of its numbers; the
kernel announces it (`HWCAP_DIT`). A signal, `fork` or a tracer's stop cleared it, and the program went on without
knowing. Its bits outlast all three now. On the old kernel `lxspec` finds the bit gone:
`tools/spec-bits-probe.py --old dit`.

## Found in review

- The two lines of `/proc/PID/status` can be 103 bytes long, for a thread on x86-64 that forced both answers, and
  there was room for 100: the next line would have run into the second. There is room for 128.
- On AArch64 a wish made in a signal's handler was undone by the handler's return, though `prctl` went on to say it
  was forced: the old registers hold the old bit. They no longer give it back (`tools/spec-bits-probe.py --old return`).
- Two functions that only the host test calls were in release kernels.

## Not shown

QEMU's emulation has none of x86-64's registers: what is written there is shown against simulated processors that
refuse whatever they did not announce, not on one. On AArch64 the bit is seen in the program's registers, not in
what a processor does with it.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 207.2 s, ARM64 262.3 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-guard` and `make test-platforms` on both architectures. On ARM64 the first run of `test-guard` failed in `net-tcp-nagle-peer`, a timing test, while other machines of mine loaded the computer; alone it passes.
- The analyser has nothing new to say on either architecture.
