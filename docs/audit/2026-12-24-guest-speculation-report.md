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

## Validation

- Whole boots with four CPUs under QEMU: x86-64 211.9 s, ARM64 295.9 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test_spec`, and the whole boots' own guests.
- The analyser has nothing new to say on either architecture.
