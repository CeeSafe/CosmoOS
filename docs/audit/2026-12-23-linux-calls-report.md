# The everyday Linux calls, 2026-12-23

The second unit of the list of gaps the owner asked to have fixed on
2026-12-23. Not a roadmap milestone, and it had no backlog line. It stands on
the `linux-locks` unit.

## Finding

A Linux program that asked for one of these got `-ENOSYS`, or an answer that
was wrong:

| Call | What it did |
|---|---|
| `sendfile`, `copy_file_range`, `preadv`, `pwritev`, `fallocate`, `truncate`, `fadvise64`, `syncfs` and their kin | `-ENOSYS`; most programs fall back, some stop |
| `waitid`, `wait4` for a process group, `rt_sigtimedwait` | `-ENOSYS`, `-ECHILD`: job control and supervisors |
| `sched_*`, `capget`, `mlock`, `close_range`, the extended attribute calls, `prctl(PR_SET_NAME)` | `-ENOSYS`, `-EINVAL` |
| `access`, `faccessat` | 0 for every name that resolved, whatever its permissions: `test -w` and `test -x` said yes |
| `madvise(MADV_DONTNEED)` | 0 with the old bytes still there: an allocator that counts on zeros hands out dirty memory |

The last two are defects and not gaps: the answer was a promise not kept.

## What changed

| Change | Where |
|---|---|
| Copies between descriptors, vectors at an offset, a file's size | `compat/linux/lxcopy.cee` (new) |
| Policies, `mlock`, capabilities, `close_range`, extended attributes; the calls by number | `compat/linux/lxmore.cee` (new), `lxhooks.cee` |
| `waitid`, `wait4` for a group | `lxident.cee`, `kernel/process/process.c` (`PROCESS_WAIT_NOEXIT`, `PROCESS_WAIT_KEEP`) |
| `rt_sigtimedwait` | `sigcalls.cee` |
| Permission checks, `faccessat2`, `renameat2` | `lxname.cee`, `kernel-services/vfs/vfs_dir.cee` (`vfs_rename_new`) |
| `MADV_DONTNEED` | `lxmem.cee` |
| A file made longer and never shorter | `kernel-services/vfs/vfs_dir.cee` (`vfs_grow`) |
| `lxcalls`, a Linux program run by rc.linux | `tests/linux/lxcalls.c`, `linux.mk`, `userland/etc/rc.linux`, `tests/boot/run_boot_test.py` |

## Proof

`lxcalls` checks each call's work, positions and refusals. The same binary
passes on Linux (6.x, x86-64), so what it asserts is Linux's behaviour and
not this kernel's.

Real programs were not run on this unit alone. In a system that has the later
units of the same list too, SQLite's, Valkey's and OpenSSL's own checks pass
from packages.

## Not done

- `fallocate` sets no space aside, and a punched hole frees none (LX-35).
- `timer_create` (LX-36), `inotify` (LX-37), `execveat`, `splice` and `tee`.
- The device files programs open (`/dev/shm`, `/dev/fd`, `/dev/random`) are
  the next unit.

## Validation

On an x86-64 Linux host, QEMU's TCG, 2026-12-23:

- Both architectures build. `make host-test`: passed.
- `make test QEMU_SMP=4`, with `lxcalls` in it: passed on both, 541
  self-tests on x86-64 and 531 on AArch64.
- `tools/lx-silent-calls-probe.py`: on both architectures the kernel from before
  this unit fails both of its questions (names, memory) with `--old`, and
  this one passes both.
- `make check-docs`, and `scripts/cee-share.py --gate` against `f3364261` and
  `origin/main`: passed.
