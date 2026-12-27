# A container's devices, terminals and programs

2026-12-24, branch `container-devices`. Backlog VFS-5 and LX-21 narrowed.
Of the fourth step to running ordinary containers: images.

## Before and after

Before: a container could be given a root, limits and a network, and the program that starts it
still stopped at its devices. It makes `/dev/null` and a few others by their numbers, mounts a
file system of terminals of its own, says which devices the container may use at all, and talks
to its monitor over a kind of socket that was not there.

After: it does all four, and a container is kept to the devices it was given.

## What changed

- **[Which devices](../kernel/process/cgroups.md)** ("Devices", invariant C6). The program that a
  container's starter attaches to a control group is checked, kept and asked at every open of a
  device and every node made for one. It can compute and jump forwards, nothing else.
- **[Device numbers](../kernel-services/vfs/design.md)**. A node in `/dev` has Linux's number, and
  `mknod` finds the device by it.
- **[Terminals](../kernel/tty/design.md)** ("File systems of terminals"). Every mount of `devpts`
  has its own, numbered from 0. `pty.c`, 532 lines of C, is CeeSafe now.
- **`SOCK_SEQPACKET`** ([Unix sockets](../kernel/ipc/design.md)): connected, and each send is read
  alone.
- **`/proc`**: a container is started by a program that has removed its own file, or stands on a
  mount that the reader does not see, so `exe` leads to the file and not to a name. The arguments
  were cut at 256 bytes, and Podman finds its helpers by theirs, which are longer.

## Found on the way

- What an instruction of a device program does not use was not looked at. In newer versions those
  parts have a meaning: a division becomes one with signs, a move one of fewer bits. The program
  would have been taken and read as another one. It is refused now, as an older Linux does.

## An independent reading

A second reading of the unit, by itself and against Linux, found nine points. Eight are changed here, each with a test:

1. `mknod` with `ptmx`'s number made a node that led to the machine's own terminals, out of any container.
2. `/dev/console` and `/dev/tty` made by number, as a container has them, were no terminals to `ioctl` and `ttyname`.
3. `/proc/self/fd/N` of a terminal led to whatever has its name in `/dev`: another one, where there are several file
   systems of them.
4. A device's node that an overlay copied up lost its number.
5. `mount` and `swapon` of a disk did not ask the control group's programs.
6. `gid=` of a `devpts` was set as the program that opened the `ptmx`, and was ignored when that one may not.
7. A `SOCK_SEQPACKET` with as many messages under way as may be was writable to `poll`, and a send said `EAGAIN`.
8. A device program detached by a descriptor that is none took off the first one, where Linux wants it named once there
   are several. (Linux wants it named whenever it was attached beside others; a single one goes here without.)
9. The number 0:0, an overlay's mark for a name that is gone, made a node that an overlay did not take for one: that
   follows in the unit on the images' storage.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 218.7 s, ARM64 276.4 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- `mknod` makes devices on a ramfs, and no disks. A disk's node has to go when the disk goes.
- `bpf` has no other programs, no maps, and no names or lists of them.
