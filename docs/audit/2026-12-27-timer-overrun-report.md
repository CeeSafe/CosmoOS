# A timer's overruns

2026-12-27, branch `timer-overrun`. Backlog LX-50.

Two faults, both since POSIX timers came (2026-12-23):

1. **Any program could stop the kernel.** `timer_getoverrun` looks whether the timer's signal
   still waits to be taken. It did so for a timer without one too (`SIGEV_NONE`), by the number
   0, or whatever number the program had written there; the shift by such a number is a kernel
   panic. It answers 0 now, as on Linux. Setting such a timer looks for a signal too since the second
   fix, and so the number is not kept any more: the review of the pull request saw that the
   smallest one would have stopped the kernel there.
2. A signal that waited while its timer was set anew kept the old setting's overruns, while
   `timer_getoverrun` said 0. Both count from nothing now, as on Linux. The signal itself stays,
   as it did (Linux drops it since 6.13; before, it kept it, with no overruns).

The second made `lxtimer` fail once in a whole boot on a busy computer: it stops a timer of 5 ms
and compares the two, and more than 10 ms had passed before the stop. The test of its fix showed
the first.

## Validation

`lxtimer`: part `read` asks timers without a signal, made with six numbers that are none;
part `overrun` waits 20 ms before it stops the timer, so that a signal with overruns waits each
time. Without the change the first stops the kernel and the second fails; both pass on Linux.
- Whole boots with four CPUs under QEMU: x86-64 223.1 s, ARM64 285.3 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.
