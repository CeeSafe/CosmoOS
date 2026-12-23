# Linux file locks, FIONBIO and clock_getres, 2026-12-23

The first unit of the list of gaps the owner asked to have fixed on
2026-12-23 ("Now I want you to fix these gaps"). Not a roadmap milestone:
USR-10 is its backlog line, and the other two had none.

## Finding

On v1.1.3 SQLite, Redis, nginx and Python's `asyncio` all failed on a few
small Linux calls. Main has since taken the socket options they set. What
was left:

| Program | Stopped at |
|---|---|
| SQLite | `fcntl(F_SETLK)` was `-EINVAL`: "disk I/O error" on every write |
| Redis, nginx, `asyncio` | `ioctl(FIONBIO)` was `-ENOTTY` |
| `asyncio` | `clock_getres` was `-ENOSYS` |
| nginx's normal mode | `ioctl(FIOASYNC)` was `-ENOTTY`: the master gives up on each worker as it starts it, so nothing answered, though one process alone served |

## What changed

| Change | Where |
|---|---|
| A lock can belong to a process, named by its handle table, or be `flock`'s; a test says which lock is in the way | `kernel-services/vfs/vfs_file.cee` (`vfs_file_lock_as`) |
| `handle_close` names its table to the object's `flush`, and a file's flush ends that process's record locks on it: POSIX's rule for a close | `kernel/object/handle.cee`, `handle_floor.c`, `kernel/include/kernel/object.h` |
| `F_SETLK`, `F_SETLKW`, `F_GETLK`, `F_OFD_*`, `flock` | `compat/linux/lxlock.cee` (new), `lxname.cee` |
| `FIONBIO`, `FIOCLEX`, `FIONCLEX`; `FIOASYNC`, `F_SETOWN` and `F_GETOWN` accepted without effect, as `F_SETFL`'s `O_ASYNC` already was | `compat/linux/lxtty.cee`, `lxname.cee` |
| `clock_getres` | `compat/linux/lxtime.cee` |
| A second `listen` on a listening inet socket is 0, not `-EINVAL` (nginx warned) | `compat/linux/lxsock.cee` |
| New calls are dispatched by `lx_unknown`, so the C table gains no line | `compat/linux/lxhooks.cee` |
| `lxlock`, a Linux program run by rc.linux | `tests/linux/lxlock.c`, `linux.mk`, `userland/etc/rc.linux`, `tests/boot/run_boot_test.py` |

## Proof

`lxlock` checks each kind of lock against every other, the closes that end
them, the waits, the refusals and the small calls. The same binary passes on
Linux (6.x, x86-64), so what it asserts is Linux's behaviour and not this
kernel's.

Ubuntu 24.04's own packages, unpacked on an installed x86-64 release build in
QEMU (2 CPUs, 1 GiB), none of them changed:

| Program | What it did |
|---|---|
| SQLite 3.45 | a table made and read; three shells writing one database at once, 45 rows of 45 there and `integrity_check` ok; a WAL database |
| Redis 7.0 | set, get, a list; a background save in a fork; an append-only file; `redis-benchmark` with 20 clients; a clean shutdown |
| nginx 1.24 | a master and two workers served every request; a reload replaced the workers; `-s quit` ended them |
| Python 3.12 | an `asyncio` server and client; `sqlite3`; threads, `subprocess`, `ssl` |

## Not done

- `SIGIO` (LX-32) and `EDEADLK` (LX-33).
- A unix socket in a message over a unix socket is still refused (LX-34):
  nginx's master logs it as it tells one worker of another's channel. The
  workers serve all the same.
- Python's `multiprocessing` needs `/dev/shm`, and Redis lowers its client
  limit to 992 because no process may open more than 1,024 files: later units.
- The locks are still one list for the whole system.

## Validation

On this commit, which stands on `fix-main-checks`:

- Builds for both architectures; the documents check and the CeeSafe share
  gate.
- Host tests under ASan and UBSan.
- Debug boots on four CPUs, `make test-chaos` and `make test-harness-retry`,
  on both architectures. The first `test-chaos` on AArch64 failed:
  `epoll-close-bench` took 9.0 s of its 8, with other boots and tests on the same
  four-CPU host. Run alone it took 4.7 s and the boot passed.

On the same code before `fix-main-checks` was under it: debug boots on one and
two CPUs, `make test-smp2` and the release boot on both architectures, the
fuzz targets, and the static analysis with nothing unexpected. The four-CPU,
chaos and retry runs had failed there on main's own known failures (NET-31,
TEST-29), which that branch fixes, and are the ones repeated above.

The boots ran under emulation (TCG). GitHub's checks run the whole matrix
again on the pull request.
