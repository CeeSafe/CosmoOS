# LX-3: a sleep that a stop interrupts ends at its own end, 2026-12-20

LX-3: a Linux process's `nanosleep` that a stop interrupted (`^Z`, then
`fg`) slept its whole request again after the continue, not what was left.

## Finding

An interrupted sleep returns `-EINTR` and marks its number with
`SIGNAL_RESTART_NOHAND` (LX-29), so the core restarts it after a stop and
not after a handler. The core restarts a call by rewinding the user's
program counter and restoring the call's number and first argument
(`arch_user_regs_restart_syscall`), so the restarted `nanosleep` reads
the same `req` and sleeps all of it again. Linux returns
`ERESTART_RESTARTBLOCK` instead. It keeps the sleep's end in the
thread's restart block and restarts the call as `restart_syscall`, which
sleeps to that end.

Measured on `main`: a 1 s sleep, stopped 200 ms in and continued 400 ms
later, took 1600 ms. On Linux it takes 1000 ms.

## What changed

| Change | Where |
|---|---|
| A relative `nanosleep` or `clock_nanosleep` that returns `-EINTR` records its end (`clock_now_ns`'s) in `thread.syscall_resume`, with a bit saying which argument is `rem`, and sets the call's number to `restart_syscall` with the no-handler mark | `compat/linux/lxtime.cee` (`sleepReportingRest`) |
| `lx_restart_syscall`: sleeps from now to the recorded end and reports what is left in `rem`, which is still in its register; with nothing recorded, `-EINTR`, as Linux's | the same |
| `restart_syscall`'s number (219 on x86-64, 128 on AArch64) | `compat/linux/sigcalls.cee` (`lx_restart_syscall_nr`, by `cfg`) |
| `lx_unknown` hands that number to `lx_restart_syscall`, so the table, which is C, needs no entry | `compat/linux/lxhooks.cee` |
| `rt_sigreturn` clears the record: a handler ran, as Linux resets its restart block | `compat/linux/sigcalls.cee` |
| `syscall_resume`, on the existing `syscall_nr, syscall_arg0` line | `kernel/include/kernel/thread.h` |
| The checks | `tests/linux/lxtest.c` (`stop_sleep_tests`) |
| The behaviour | `docs/compat/linux/api.md`, `design.md`, `invariants.md`, `testing.md` |

An absolute `clock_nanosleep` is restarted as itself, as before: the same
call waits for the same end. The user's registers come back as Linux
leaves them. The core restores the first argument from `syscall_arg0`,
which is still the original, and only the number register changes, as
Linux's `restart_syscall` changes it.

There are no new C lines (`cee-share.py --gate`). The field is declared on
an existing line of `thread.h`.

## Tests

On the mini, at `5473702c`:

| Run | Result |
|---|---|
| CeeSafe gate | no tree has more C to convert |
| The checks alone, against `main`'s kernel (x86-64 `QEMU_SMP=2 make test`) | `LINUXTEST: FAIL (3 checks)`: both sleeps 1600 ms, and `restart_syscall` not `-EINTR` |
| The fix, x86-64 debug `QEMU_SMP=2 make test` | `boot-test: PASS`, `LINUXTEST: PASS`, `SHTEST: PASS` |
| The fix, AArch64 debug `QEMU_SMP=2 make test` (the other number) | `boot-test: PASS`, `LINUXTEST: PASS`, `SHTEST: PASS` |
| Hyper-V | `SELFTEST: PASS` (541) |

The checks: a child's 1 s `nanosleep` without `rem`, and a relative
`clock_nanosleep` with one, are each stopped 200 ms in and continued
400 ms later. Each must end within 400 ms of 1 s, or of the continue if
that came later. Then `restart_syscall` with nothing recorded must return
`-EINTR`: `busybox_needs`' handler-interrupted sleep left a record, and
its `rt_sigreturn` cleared it.

## Not done

- A record left by a sleep that a handler interrupted stays until that
  handler's `rt_sigreturn`. A handler that never returns (`longjmp`) leaves
  it there, so a direct `restart_syscall` would sleep to that old end,
  which has usually passed. Linux has the same window until its next
  restart block.
- `poll` with a timeout, which Linux also restarts through its restart
  block, is restarted after a stop with the same arguments, so it waits its
  whole timeout again. The other calls Linux restarts that way (`futex`
  waits) were not checked.
