# VFS-13: file locks, 2026-12-22

Asked for by the owner on 2026-12-22, for CeeVM's host agent on CosmoOS
(CeeVM `research/FLEET-PLAN.md`, F4): the agent, its catalogue of virtual
machines and every running machine hold a lock on a file, so that two
programs never work on one machine and a program that died holds nothing.
CosmoOS had no file locks of any kind: the Linux personality refuses
`fcntl` locks with `EINVAL` (backlog USR-10), and CeeSafe's runtime answers
`File.lock` with `Unsupported` there. Not a roadmap milestone: a backlog
item, VFS-13, opened and closed by this unit.

## Decision

Advisory locks on ranges of a regular file's bytes, **owned by the open
file**, as Linux's open-file-description locks are and as CeeSafe's
`File.lock` asks for on every system that has them. The other two models
were not taken:

- POSIX's process-owned record locks lose every lock a process has on a
  file when it closes any handle of that file. A library that opens and
  closes a file its program has locked drops the lock without a word.
- A whole-file `flock` cannot lock a range, and CeeSafe's interface has
  ranges.

A lock that the open file owns needs no bookkeeping at process exit: the
file's last put gives its locks up, and a process that dies has its handles
closed. `docs/kernel-services/vfs/design.md`, "File locks", has the rules.

## What changed

| Change | Where |
|---|---|
| The locks: `vfs_file_lock`, one list under a leaf spinlock, a waiters' queue, and the release of a file's locks at its last put | `kernel-services/vfs/vfs_file.cee`, `kernel/include/kernel/vfs.h` |
| `SYS_file_lock` (123): a shared lock needs a handle open for reading, an exclusive one a handle open for writing | `kernel/syscall/files.cee`, `native.cee`, `kernel/include/uapi/cosmo/syscall.h` |
| `locktest`, a CeeSafe user program run by rc.test, which starts itself twice more | `userland/system/locktest.cee`, `scripts/cee-gen.py`, `userland/userland.mk`, `userland/etc/rc.test`, `tests/boot/run_boot_test.py` |
| The design, the kernel call, the system call's row, the backlog and the history | `docs/kernel-services/vfs/design.md`, `api.md`, `docs/kernel/syscall/api.md`, `docs/backlog.md`, `docs/history/subsystem-units.md` |

No libc wrapper: a native program calls `cosmo_syscall4(SYS_file_lock, …)`.
The two new lines of C (the number, and the kernel function's prototype)
are offset by the two doubled blank lines of `kernel/core/lockdeptest.c`,
in the same tree (`scripts/cee-share.py --gate`).

## What `locktest` checks

- An exclusive lock keeps a second open of the file out of its bytes
  (`EAGAIN`, and a test answers 2, the kind in the way; 1 where only shared
  locks are), and not out of the bytes beside it.
- The owner takes its own bytes again; a test by the owner answers 0.
- An unlock inside a lock cuts it in two; unlocking everything leaves
  nothing.
- Two shared locks coexist; an exclusive lock over one of them is refused
  until the other owner unlocks, then replaces the owner's own shared lock
  on those bytes only.
- A duplicated handle is the same owner, and closing it gives nothing up.
- A handle open for reading takes a shared lock and is refused an exclusive
  one (`EBADF`); the bad operations, the ranges past 2^63 - 1 and an
  unknown handle are refused.
- A second process that waits for a locked byte is still waiting after
  300 ms, and ends with the lock once the byte is unlocked.
- A third process takes a lock and ends without unlocking: the byte is
  free afterwards. A closed file's locks are gone.

## Not done

- The Linux personality's `flock` and `fcntl` locks (USR-10 stays open):
  `F_OFD_SETLK` and `flock` fit these locks; classic `F_SETLK` is owned by
  the process and needs its own rule.
- Deadlock detection, and an order among waiters: two owners that wait for
  each other wait until one is killed, and shared locks that keep coming
  can starve an exclusive waiter.
- An index by vnode: every call walks the whole list. Right for a lock
  file per service; wrong for a database's thousands of ranges.
- No kernel self-test and no host test of the list's arithmetic: the user
  program is the test.
- `EINTR` for a waiter whose process is killed is the kernel's ordinary
  killable wait and was not exercised: nothing can read a dead process's
  result.

## Validation

On an Apple silicon Mac under QEMU, 2026-12-22:

- `make ARCH=x86_64 BUILD=debug QEMU_SMP=1 test`: PASS, 541 self-tests, the
  user-mode suite, and `LOCKTEST: PASS`.
- `make ARCH=aarch64 BUILD=debug QEMU_SMP=1 test`: PASS, 531 self-tests,
  with `LOCKTEST: PASS`.
- The VFS's host test alone (`out/x86_64-debug/host/test_vfs`, which links
  `vfs_file.c`): PASS, its digest unchanged: a file that never took a lock
  is released as before.
- `make cee-check` and `make check-docs`: PASS.
- `scripts/cee-share.py --gate origin/main`: no tree has more C.
- Under Hyper-V with nested VT-x on an Intel host, built there from this
  branch (`tools/hyperv-vmx-run.sh --until 'LOCKTEST: (PASS|FAIL)'`,
  2 CPUs): 541 self-tests PASS, `LOCKTEST: PASS`.

After the review of the first commit (the rules moved into safe functions
over borrowed records, `unsafe` left around the list's links and the C
calls): both boot tests and the VFS host test again, PASS, with
`LOCKTEST: PASS`; and the Hyper-V run again, built there from that commit:
541 self-tests PASS, `LOCKTEST: PASS`.

Not run: the full matrix (the owner's instruction of 2026-12-09 puts the
Hyper-V self-tests and the targeted QEMU boots in its place), so no
release build, no SMP 4, no fuzzing and no stress run of this branch; the
other host tests on the Mac, where `tests/host/test_ntfs_shrink.c` does not
compile (`mkdtemp` is not declared there; not this change's file); and
locks on a cosmofs file (the locks do not know the file system; `locktest`
uses /tmp, a ramfs).
