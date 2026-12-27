# A thread's own view of files

2026-12-24, branch `thread-views`. Backlog SEC-23 narrowed.
Of the fourth step to running ordinary containers: images.

## Before and after

Before: only a program with one thread could ask for mounts of its own. Podman is written in Go,
whose programs always have several, and it does its work with mounts on one of them: the call
was `EINVAL` and it gave up.

After: a thread can have mounts, a root and a working directory of its own, as on Linux. The
other threads stay where they are.

## What changed

- `view.cee` holds what a program finds files by. Each process has one view, and a thread may
  have another ([design](../kernel/process/design.md), "A thread's own view").
- The code for `chdir`, `chroot`, and for reading the root and the directory moved there from
  `process.c`, 250 lines of C, with its rules as they were.
- `chroot` and `setns` into a mount namespace ask that nobody else uses the *view*. They asked
  that the process has one thread.
- `/proc/PID/task/TID/mountinfo` and `ns/mnt` are that thread's.

## An independent reading

A second reading of the unit, by itself and against Linux, found five points. Each is changed and has a test in `lxns`,
but where it says otherwise:

1. A thread's view was given back while the thread was still in its process's list, so another process that read
   `/proc/PID/task/TID/mountinfo` at that moment could follow memory that was free. (No test sets the two against each
   other. A thread gives it back itself now, under the lock that a reader holds.)
2. `umask` was the process's, so a thread with a view of its own changed it for all. On Linux it is part of the view.
3. A `chroot` of one thread took `/proc/self/exe` away from every thread. Go's container tools start themselves again
   by that name.
4. A thread that had been joined still counted among the users of its view until the kernel had cleaned up after it, so
   a `chroot` right after a join could be `EINVAL`. And threads with views of their own counted as users of the
   process's.
5. A thread that had ended was shown with its process's mounts and namespaces. On Linux it has none: `ENOENT`.

## GitHub's reviewer

It found two more on the pull request:

1. When the first thread went into a root of its own, the others lost `/proc/self/exe`, which looked at that thread's
   root. A thread asks for itself now. `lxns` has it.
2. `fchdir` took memory for a copy of the name. `pivot_root` calls it when the mounts have changed already, and with no
   memory the working directory kept its old name. It takes none now.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 219.0 s, ARM64 278.2 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- UTS, IPC and PID namespaces are still a process's (SEC-23). Container tools make those with
  `clone`.
- `/proc/PID/cwd` and `root` are the first thread's, also under `task/TID`.
