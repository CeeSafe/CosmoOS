# A container's own view

2026-12-24, branch `container-view`. Backlog SEC-10 and VFS-5 narrowed, SEC-22 and SEC-23 opened.
The first of four steps to running ordinary containers; the limits, the network and the images follow.

## Before and after

| | Before | After |
|---|---|---|
| Mount namespaces | which mounts are seen | and where each is, what it refuses, and which is the root |
| `mount --bind`, `--move`, `-o remount`, `umount -l` | `EINVAL` | as on Linux |
| `pivot_root` | not there | the caller's mount namespace has a root of its own |
| Process domains | the machine's numbers | from 1, for a Linux program's; and an init that all of it ends with |
| `/proc` in a domain | its processes, by the machine's numbers | by its own |
| System V shared memory | one table | one for each IPC namespace |
| `unshare`, `setns`, `clone(CLONE_NEW*)`, `/proc/PID/ns` | `ENOSYS`, `EINVAL`, not there | mount, UTS, IPC and PID namespaces |

## How it is done

- [Binds, a namespace's own root, namespaces as files](../kernel-services/vfs/design.md).
- [Process domains with numbers of their own, and namespaces for a Linux
  program](../kernel/security/design.md) (§1c, §1h).
- [The calls](../compat/linux/design.md) ("Mounting", "Namespaces").

Nothing about a container is in the kernel: these are the parts, and a program puts them together.

## Found on the way

- `/proc/PID/fd/N` led to a file by its name, so a file that had been removed or renamed could not be
  opened through it. Such links lead to the file itself now.
- A process that was refused by a domain that had ended still became the first process of a new one
  inside it. `test_domain` found it before anything used it.
- `/proc` asked for the number of mounts with a directory's lock held, under the lock that is taken
  before such a lock. The lock checker said so in the first boot; the count is read without a lock now.
- Nothing could be mounted over a name in `/proc` or `/sys`: the call succeeded and no lookup saw it,
  because these make their nodes anew each time. The one that is mounted on is kept now.
- Opening `/proc/self/fd/N` for writing would have gone round a mount that is read-only: it opened the
  file and forgot the mount it had come by. It goes through that mount now (`lxns`, `binds`).

## An independent reading

A second reading of the whole change before its first pull request
(2026-12-26) found twelve faults that none of its tests had shown. All are
fixed, and all but the last one of this list has a test that fails without the fix:

- `pivot_root` left a process that had called `chroot("/")` in the old root,
  and one that had started there kept `/proc/PID/exe` as a name that is
  another file's in the new one.
- A tmpfs's options went to the directory it covered when the target was
  `.`: its mode and owner, and its size to the whole file system.
- `..` could still climb out of a bind in the middle of a rename, and through
  a directory that was found in one that had left already.
- A mount over a file of `/proc` froze that file's text for every other
  namespace.
- A mount namespace could hold itself.
- `MS_MOVE`, `pivot_root`, `MNT_DETACH` and a remount could use a mount that
  another thread had just taken away.
- The first process of a domain never got a signal from inside that it had
  blocked to wait for, as `tini` does.
- A recursive bind failed when a mount below it was hidden or renamed.
- A program could be mapped from a mount that runs none.
- A first process that could not be started for want of memory left its
  domain without an init for good.
- `setns` into a mount namespace undid a `chroot` with `PRIV_SYS_ADMIN` alone.

## Validation

- `lxns`, nine parts, in the system on both processors.
- `test_domain` (new), `test_vfs`, `test_mountns`, `test_procfs`, `test_fsctl` on the host.

- Whole boots with four CPUs under QEMU: x86-64 256.0 s, ARM64 309.1 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make test-net-login` on x86-64; `make host-test`, with every fuzz target for 1,000 runs; and `lxns` on release kernels of both processors, whose new parts fail on the system before the fixes.
- The analyser has nothing new to say on either architecture.

GitHub's first run of this found what the above had not covered. Two tests said how things had been: `test-busybox`,
that a remount is refused, and `test-net-login` on ARM64, that `rm` of a file on a mount for reading asks nothing
(`access` answers `EROFS` now, as on Linux, so BusyBox's `rm` asks). That it did not ask on x86-64 showed that `access`
there, its own call, had only ever said whether a name exists; it is `faccessat` now. And the analyser took a record
that is allocated zeroed for one with garbage in it; the record is written whole.

GitHub's reviewer found four more, which `lxns` has a part for each of now:

- A file that was open when its mount went could be mapped to run though the mount had refused that; and one on a bind
  could not be written any more though nothing had refused it. What a namespace refused through a mount it lets go of
  stays with the mount.
- After `pivot_root(".", ".")` the old root, which is then on the new one, could not be unmounted by `.`.
- What was mounted on a directory of `/proc` through a bind of it was not seen, since such a directory is made anew at
  each look, and the bind's own with it.
- `/proc/PID/root` led nowhere for a process that had never had a namespace or a root of its own.

A run of the tests on GitHub stopped then in `lxns`, and showed a fault that `main` has: a file system in memory whose
root alone is in use, by a process that stands there or by a bind, counted as not in use, since the one reference that
such a root has of its own was taken for two. It could be unmounted, and its next use was of memory that was freed.

## Gaps

- No user namespace: only a privileged program makes a container, and its root is uid 0 (SEC-22).
- Namespaces are a process's, not a thread's, and the numbers inside skip (SEC-23).
- A bind of one file of `/proc` shows the text of the moment it was made (VFS-5).
- No network or cgroup namespace yet, no overlay filesystem, and no mount propagation.
- A walk through another process's `/proc/PID/root` crosses the mounts that the reader sees.
