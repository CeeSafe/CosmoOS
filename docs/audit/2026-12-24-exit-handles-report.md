# An exit is told after its handles are closed

2026-12-24, branch `exit-handles`, on main at 9923aae7.

## What was seen

One of the GitHub checks on another change, `entropy boots (aarch64)`, failed in the
user-mode suite (run 51474817128):

```text
[ INFO] process: pid 725 'locktest' created, entry 0x0000000000400190, 3 segments
LOCKTEST: FAIL
[ INFO] process: pid 725 'locktest' exited with status 0 (4 syscalls)
an ended process kept its lock
```

The parent had collected the child, and says so before the kernel has logged the exit.

## The cause

`process_last_thread_gone` published `EXITED`, handed on the children, ended the
session, and only then closed the handles. `waitpid` collects a child as soon as it is
`EXITED`. A parent asleep in `waitpid` is woken at the end and never sees the gap; one
that looks for the first time in those microseconds does, and goes on while the
child's files are open. Then a lock is still held, a port still taken, a pipe not yet at
its end. A shell script that starts a program again, or takes a lock file after a
program that had it, can fail that way once in many thousand times.

The address space had the same gap until the exit-space unit (P34) moved it before
`EXITED`; the handles stayed.

## The change

The handles and the working directory go right after the address space, before the exit
is published (P40), as in Linux's `do_exit`. No lock is held there, as none was before,
so closing may still sleep. Meanwhile the process reads as running with no threads, as
it already did while its memory was given back.

## Validation

- `exit-space-order` has the child hold a lock by a handle, and takes it at the exiting
  hold.
- `tools/exit-handles-probe.py`, where the ending process rests 20 ms before it closes
  its handles and the parent looks again and again:

| | x86-64 | AArch64 |
|---|---|---|
| The change | the lock was given up, `exit-space-order` passes | the same |
| `--old`: the same rest without it | the lock was kept, `exit-space-order` fails | the same |

- `make test QEMU_SMP=4`, debug builds with every self-test: x86-64 541, AArch64 531, PASS.
- `make host-test`: PASS.
