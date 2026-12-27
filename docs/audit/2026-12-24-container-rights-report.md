# What a container's root keeps

2026-12-24, branch `container-rights`. Backlog LX-27 closed.
Of the fourth step to running ordinary containers: images.

## Before and after

| | Before | After |
|---|---|---|
| Capabilities | six privileges, each kept or given up whole | each of Linux's 41 can be given up, and the rest works |
| `prctl`: bounding set, subreaper, parent-death signal | `EINVAL` | as on Linux |
| `O_PATH` | ignored: the file was opened | names a file without opening it |
| `execveat` | `ENOSYS` | runs a program by a descriptor |
| `/proc/PID/status` | no capabilities | `CapInh` to `CapAmb` |

A container tool gives a container's root eleven capabilities: it may give files to other users,
bind port 80 and end its own programs. With whole privileges it either kept far more than that
(all of `PRIV_SYS_ADMIN` for the right to change a file's owner) or could not start.

## How it is done

- [Parts of a privilege](../kernel/security/design.md) (§1), and invariant S21: what was given up
  does not come back.
- [The calls](../compat/linux/design.md), "Smaller calls".

A process that never gave up a part takes the path it always took: one test of a word that is 0.

## Found on the way

`lxpriv` was written after the code had run Podman for hours, and found two faults in it at once:
`execveat` on a descriptor that is not open halted the machine (a reference dropped that had never
been taken), and `readlinkat` with an empty path did not read the link that `O_PATH` had named.

`path_normalize` had no caller left but its own test, and is gone.

## An independent reading

A second reading of the unit, by itself and against Linux, found five points. Each is changed, and has a test but for
the last:

1. `poll`, `epoll_ctl` and `F_SETFL` on a FIFO or a terminal that `O_PATH` had only named asked its driver, which looked
   for what an open leaves there. Any user could halt the machine with it.
2. An `ioctl` on such a descriptor reached the driver of a device that the caller may not open: `/dev/loop-control`, a
   disk, the console. The native calls that take a terminal or a loop device's file refuse one too now.
3. The signal that `PR_SET_PDEATHSIG` asks for ended a process that has a handler for it or that ignores it.
4. `/proc/self/fd/N` opened with `O_NOFOLLOW` opened the file, and not the link or nothing.
5. The security design named `SYS_NICE` where the kernel asks for `SYS_PTRACE`.

## GitHub's reviewer

It found three more on the pull request, and `lxpriv` has each:

1. A script by a descriptor that `exec` closes was started, and its interpreter then found nothing to open. It is
   `ENOENT` now, before the old program is gone.
2. `/proc/self/fd/N` of a pipe, opened with `O_PATH`, gave the open pipe, on which every call works. It is `ENXIO`: a
   pipe has no node here to name. Linux gives a descriptor that only names it.
3. The signal of `PR_SET_PDEATHSIG` stayed asked for when the effective ids changed.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 222.5 s, ARM64 281.4 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- The sets are a process's. On Linux each thread has its own.
- No ambient set, and no capability without an id 0: a program that runs as another user holds none.
- `PR_SET_PDEATHSIG` goes by the parent process, on Linux by the thread that made the child.
