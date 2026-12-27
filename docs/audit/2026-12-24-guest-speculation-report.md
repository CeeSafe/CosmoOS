# Guests and speculation

2026-12-24, branch `guest-speculation`, on `exit-sheds`. Backlog SEC-18.

## Before and after

Before: the defences against speculative execution were between programs, and between them and the kernel. A
guest of the hypervisor was taken for a friend: its branches could steer the kernel, the program that runs it or
the next guest, and it could read what the processor's buffers held.

After: a guest is treated as a program that somebody else wrote, on both architectures.

## What changed

- `spec.cee` on each architecture remembers who ran last on each CPU, guests included, and has the processor
  forget when that changes. `vcpu_run` goes through it on its way back to the program.
- `svm_run.S` and `vmx_run.S` clear the internal buffers as the last thing before the entry, and refill the
  return stack before the first return after an exit.
- Intel processors that look for a guest's address in the first cache get it emptied before each entry.
- `hv_el2.c`: the branch history is filled when a guest has stopped.
- The boot log names a processor that has no way to do it.

## What it costs

On the processors that need them: one IBPB for each `vcpu_run` that ran a guest and one before the entry, some
thousands of cycles together; none for an exit that the kernel answers itself. It could not be measured here, as
QEMU's emulation has none of these.

## Not shown

That a secret cannot be read: this takes the processors and the published attacks. Nothing here has run on one.

## What the review of the pull request changed

1. The first cache was emptied before the entry's own code put the kernel's registers on the stack, which brought them
   back into it. `vmx_run.S` empties it after them now, before it reads the guest's.
2. Trying that in a release image showed that no virtual machine could be made there: the emulated processor never came to
   the guest's first instruction when the look at `x86_spec_clear` jumped over the `VERW` before `VMRUN`. A debug image
   always clears, so the whole boots had not shown it. AMD's entry clears always now, and `make test-busybox`, which runs
   on release images, asks whether a guest can run.

`vmx_run.S` has not run since the change: no Intel processor with VT-x is here, and QEMU does not emulate it.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 211.9 s, ARM64 295.9 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test_spec`, and the whole boots' own guests.
- The analyser has nothing new to say on either architecture.
