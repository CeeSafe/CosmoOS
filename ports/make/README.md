# ports/make

GNU make, the `make` package. `pkg install make`, and a program whose source
has a makefile builds on the system itself, with its own compiler
(`ports/tcc/`).

| Source | Version | SHA-256 |
|---|---|---|
| GNU make | 4.4.1 (`make-dfsg_4.4.1.orig.tar.xz`, Debian's source archive as Ubuntu's serves it) | `3b16b00ea1079af9f8096bbc71ff7cc00c249fc6a862003da3c42308a0adb0fe` |

It is the release without its manual, whose licence Debian does not take.
`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). The digest is the one in Debian's signed
description of the source (`make-dfsg_4.4.1-2.dsc`), and the file's as
fetched on 2026-12-24. The signature was not checked. GNU's own archive,
`make-4.4.1.tar.gz`, could take its place: the recipe needs the manual's
directory made only because it is not there.

## The build (`make.mk`)

`configure` through BusyBox's `cc` wrapper (a static link), without Guile,
loadable objects, which a static program cannot use, and translations. The
library in its source is built first: musl's `glob` lacks what make asks of
one, so make uses its own.

GNU make's own tests pass with the x86-64 program on Linux: 128 groups, 1,390
checks. Two groups must be run by an ordinary user, and one with the usual limit
on open files.

## The package (`package`)

`/usr/bin/make`, mode 0755. Its licence is the GPL, version 3 or later; the
source is the archive above, unchanged.

## Tests

`tests/makeport/check.sh`, in two places. In `make SELFTEST=0 test-ports`
(step m, `docs/pkg/testing.md`) the installed package builds a small project
and zlib. In `make BUILD=release test-selfhost` (stage `make`,
`docs/userland/testing.md`) GNU make is built from its source by this make and
the system's `cc`, and by the result again, the same byte for byte; that one
builds BusyBox (stage `busybox`).
