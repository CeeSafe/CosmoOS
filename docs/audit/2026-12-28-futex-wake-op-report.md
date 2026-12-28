# Waking on two words: the report (2026-12-28)

Branch `futex-wake-op`. Found by running Ubuntu's own programs with windows on CosmoOS's
desktop: `featherpad`, an editor made with Qt 5, stayed asleep before its first window.

## The defect (LX-51)

`futex`'s operation 5, `FUTEX_WAKE_OP`, was `ENOSYS`. It changes one word and wakes waiters
on two, in one call. Qt keeps a semaphore's count and its waiters' mark in one 64-bit word
and releases it so (`QSemaphore::release`), and does not look at the answer. A thread that
starts `QDBusConnection` waits for it on such a semaphore, so every program made with Qt's
widgets stopped there, without a word. A trace of its calls showed it:
`futex(…, FUTEX_WAKE_OP_PRIVATE, 1, 2147483647, …) = -1 ENOSYS`.

## What changed

- `uaccess.S`, both architectures: `arch_swap_user_raw`, a compare and exchange of a user's
  word, whose instructions have their entries in the exception table. x86-64: `lock
  cmpxchg`; AArch64: `ldaxr` and `stlxr`, tried again when the store lost the monitor to a
  fault that was serviced.
- `uaccess.cee`: `swap_user_word`, with the checks and the access window of the copies.
- `futex.c`: `futex_wake_two`, which wakes on two words with both buckets locked, as
  `futex_requeue` has them. A first version made two calls of `futex_wake`; the pull request's
  review found that a waiter which `FUTEX_REQUEUE` moved from the second word to the first
  between them was found by neither, and slept on.
- `lxtime.cee`: `FUTEX_WAKE_OP`, with its five changes, its six comparisons and the shifted
  number. It is made of the change and `futex_wake_two`.

On Linux no other `futex` call comes between the change and the wakes either. Here one may. A
waiter that comes in between goes to sleep only if its word is what it expects after the
change, and one that is moved in between is on one of the two words when both are locked.

## What is still missing

The operations of priority-inheriting mutexes, and a bitset other than all ones: `ENOSYS`.

## Tests

- `lxtest`, `wake_op_tests`: each change and each comparison both ways, with a sleeping
  waiter on the second word; the errors, a word that may only be read among them; two
  threads that add to one word 5000 times each with nothing lost; and a sleeper that another
  thread moves between the two words without end, which each of 3000 calls wakes.
- `tools/futex-wake-op-probe.py`: the boot test with the fix, without it (`--old`), and with
  the two wakes apart, as they first were (`--apart`).

## Validation

- `make test`, debug, four CPUs: PASS on x86-64 and AArch64, `lxtest` with it.
- `make host-test`: PASS. `tools/futex-wake-op-probe.py`: PASS on both, in its three modes.
- `featherpad` 1.4 of Ubuntu 24.04 in a chroot on x86-64: slept before; opens its window
  now and takes typing.
