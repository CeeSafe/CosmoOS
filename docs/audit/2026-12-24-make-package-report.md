# GNU make as a package: the report (2026-12-24)

Branch `make-package`. The base system has had a C compiler since 1.2, and nothing to
run a makefile with.

## What changed

- `ports/make`: GNU make 4.4.1, `pkg install make`.
- `/usr/bin/ar`, `/usr/bin/ranlib` and `/usr/bin/ld`: TinyCC makes libraries and links
  by itself, and `configure` scripts ask for the three by name.
- `patch`, in the base system: BusyBox's.
- TinyCC, four patches: a device named as the output is written to;
  `-Wp,-MD,FILE` is taken as gcc takes it; a string in parentheses initialises an
  array; and libraries can be linked as a group.

With that, what the system has builds GNU make and zlib from their sources, a part of
roadmap 1.2's A2.

**To do before a release:** put the archive in this repository's `pinned-sources`
release, as the other ports' are.

## A defect found on the way

`cc -o /dev/null x.c` as root replaced `/dev/null` with a regular file, as TinyCC
removes the output first. `configure` scripts run such commands. Everything that was sent
to `/dev/null` afterwards went into that file, and what read from it got it back. The
build of zlib in the same system then went wrong in odd ways.

## BusyBox

The system's compiler and this make build all of BusyBox 1.37.0 as well, and what they
build passes the same tests of its own as the system's. On an installed
system that takes too long for a test, though. On x86-64 it was not done after 16
minutes under QEMU, with the processors idle most of the time: the filesystem reads the
same directories and inodes from the disk again and again, as it keeps 256 KB of them in
memory. That was a gap of its own (CFS-45), closed by the
`metadata-cache` unit, and `make test-selfhost` builds BusyBox since.

CI's ports test had used up to 38 of its 40 minutes, most of them for building the ports,
and has 60 now.

## What it does not do

- TinyCC has no C++, and makes slow programs. A larger compiler is not a package yet.
- The archive is Debian's, without GNU's manual. Debian's signature on its digest was
  not checked.

## Tests

GNU make's own test suite with the x86-64 program, on Linux: 128 groups, 1,390 checks,
pass. `tests/makeport/check.sh` passes on an installed system, in `make test-ports` and in
`make test-selfhost`:

- Whole boots with four CPUs under QEMU: x86-64 284.5 s, ARM64 379.7 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, the guide's pages against the release image on x86-64, `make BUILD=release test-selfhost` and `make SELFTEST=0 test-ports` on x86-64 and ARM64. `test-ports` first failed on both when it removed zlib's sources in `/tmp`; that was the kernel's fault (VFS-20, `tmp-listing`), and it passes with that fixed.
- The analyser has nothing new to say on either architecture.
