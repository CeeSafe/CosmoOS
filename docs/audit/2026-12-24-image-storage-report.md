# How images are kept: the report

2026-12-24, branch `image-storage`. Backlog LX-10 closed. Of the fourth step to running
ordinary containers: images.

## Before and after

Before: an overlay showed a stack of folders as one, and only CosmoOS itself could write what it
keeps in them. A container tool unpacks each layer of an image into a folder and marks there what
the layer removes or replaces, in the way Linux has for that; the marks were refused.

After: they are taken, and mean the same. Podman loads, runs, commits and builds images.

## What changed

- **Marks of a layer** ([Linux personality](../compat/linux/design.md)): `mknod` of device 0:0
  is a whiteout, which `stat` shows as that device, and `trusted.overlay.opaque` is the one
  extended attribute there is.
- **Seals of a memfd**: a promise that a file in memory will not change any more, which nothing
  takes back. The program that starts a container runs from a sealed copy of itself, so that a
  container cannot change the program that will be started next.
- **`chroot` with threads** ([P39](../kernel/process/invariants.md)): it was refused to a process
  whose other threads use the same directories. A Go program always has some, and unpacks images
  behind a `chroot`. It holds for all of them now, as on Linux.
- `/var/tmp`, on the disk: `/tmp` is in memory and too small for an image.
- `/proc/PID/status` has `NoNewPrivs` and `Seccomp`. `pkg` looked for its own privileges as
  "Privs:" anywhere in that text, took the new line for them, and refused every install; it reads
  the line of that name now. The boot test's package part found it.

## An independent reading

A second reading of the unit found three points. Two are changed, and have tests:

1. A memfd that was a virtual machine's memory could be sealed against writes, which the guest went on doing; and a
   sealed one could become a guest's memory. `EBUSY` and `EPERM` now.
2. `stat` of a link that `O_PATH` had named, by its descriptor's name in `/proc`, said the device 0:0, which only a
   whiteout is; and `fstat` of a whiteout said that it is a link.

The third is no fault: a `chdir` in one thread while another one calls `chroot` can leave the process in a directory
outside its new root. A walk that starts outside the root is refused, so it leads nowhere.

## GitHub's reviewer

It found four more on the pull request. Three are changed:

1. A listing told of a whiteout as a link, while `stat` calls it a device. `lxtest` has it.
2. `/proc/PID/task/TID/status` had the first thread's `Seccomp` for every thread. `lxseccomp` has it.
3. The native `mmap` of a sealed memfd by a descriptor that may write was refused also for reading, by the check that
   the memory code makes again. It makes the same check as Linux's now. No test here has a native program with a memfd.

The fourth is as on Linux and stays: `trusted.overlay.opaque` asks for `CAP_SYS_ADMIN` and not for the right to write
the directory (`xattr_permission`).

## Validation

- Whole boots with four CPUs under QEMU: x86-64 221.2 s, ARM64 279.5 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- Extended attributes of a user's own (`user.*`) and file capabilities (`security.capability`)
  are kept by no file system, so an image's programs with file capabilities run without them.
- A whiteout made by CosmoOS is a symbolic link on the disk. Another system that reads the disk
  sees that link.
