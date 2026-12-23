# Device files, the memory map and /proc/sys, 2026-12-23

The third unit of the list of gaps the owner asked to have fixed on
2026-12-23. USR-7 is a part of it. It stands on the `linux-calls` unit.

## Finding

Files that Linux programs open without asking were not there:

| Missing | Who stops |
|---|---|
| `/dev/shm` | `shm_open` and named semaphores: Python's `multiprocessing`, PostgreSQL |
| `/dev/random`, `/dev/urandom` | scripts, and programs older than `getrandom` (USR-7) |
| `/dev/fd`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr` | a shell's `<(command)`; scripts that write to `/dev/stderr` |
| `/proc/self/maps` | glibc's `pthread_getattr_np`, garbage collectors, sanitizers |
| `/proc/sys` | Redis, Go and Python read limits and the boot's identity there |

`/proc/self/fd/N` was a link whose text named no file for a pipe, an unlinked
file or a memory file, so none of them could be opened by it.

## What changed

| Change | Where |
|---|---|
| The devices, `/dev/shm` and the links | `kernel-services/vfs/devnodes.cee` (new) |
| A program's own descriptors opened by name | `compat/linux/lxio.cee`, `kernel-services/vfs/vfs_walk.cee` (`vfs_reopen`) |
| `maps`, `statm`, `comm`, `mounts`; `/proc/sys` | `kernel-services/filesystem/procfs/procmore.cee` (new), `procfs.cee` |
| `lxdev`, a Linux program run by rc.linux | `tests/linux/lxdev.c`, `linux.mk`, `userland/etc/rc.linux`, `tests/boot/run_boot_test.py` |

procfs's P2 kept `maps` and `/proc/sys` out by choice. Its rule for an
exception is P4's, a file that a Linux program opens by that path, and both
meet it; the design says what each costs.

## Proof

`lxdev` passes on Linux (6.x, x86-64) as it is, so what it asserts is Linux's
behaviour. `tests/host/test_procfs.c` lists, looks up and reads the new files
in random worlds, with allocations failing, and nothing is left over.

@@PROGRAMS@@

## Not done

- `/sys` (LX-38).
- A mapped file's path in `maps`: a vnode keeps no name.

## Validation

@@VALIDATION@@
