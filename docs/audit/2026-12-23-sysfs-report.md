# /sys (2026-12-23)

Backlog LX-38. Programs made for Linux learn from `/sys` how many processors there
are, which disks and partitions, which network interfaces and PCI devices. Here
the directory did not exist: `lscpu` printed little, `lspci` and `lsblk` nothing.

## What changed

- `kernel-services/filesystem/sysfs/sysfs.cee`: a file system of Linux's paths and
  texts, made at each read from the kernel's own lists. The design, with what each
  path says, is in
  [its documents](../kernel-services/filesystem/sysfs/design.md).
- `/etc/rc` makes `/sys` and mounts it, on the live system and on an installed one.
- `blkctl.cee` gives one block device to the kernel as it lists them to programs.

`/proc`'s design said that `/sys` was not wanted because `sysctl` has the facts.
Linux programs do not read `sysctl`, so that is changed there.

## Tests

- `test_sysfs` (host): every kind of text to the byte, a walk of the whole tree, a
  device that leaves, each allocation failing.
- `lxsysfs`, in every boot test and on Linux 6.18.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 195.8 s, ARM64 236.4 s. `make host-test` passes.
- The guide's pages pass against the release image on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- Which processors share a core is not told: each is a core of its own.
- No links from an interface or a disk to its PCI device, and no
  `devices/pci...` tree.
- No `class/dmi`, `class/tty`, `class/thermal`, `power/`, caches or vulnerabilities
  under `cpu/`, and nothing for `udev`.
- Nothing can be set here: `echo 1400 > .../mtu` is refused. At first it wasn't: the
  VFS took the bytes into the page cache, answered that all was well, and dropped
  them when the file was closed. `/proc`'s files that only tell had the same fault on
  main. The whole boot found it (`lxsysfs files`), and `file_pwrite` answers `-EIO`
  now for a file that neither writes nor keeps pages.
