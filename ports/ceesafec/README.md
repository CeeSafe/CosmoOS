# ports/ceesafec

ceesafec, the compiler of CeeSafe, the language that CosmoOS's kernel is
written in: the `ceesafec` package. With it and the system's own `cc`
(`ports/tcc/`) a CeeSafe program is checked, turned into C and built on
CosmoOS itself.

| Source | Version | SHA-256 |
|---|---|---|
| CeeSafe | 0.95.134 (`ceesafec-0.95.134-seed.tar.gz`, of the release `v0.95.134`) | `4960d43e712b8daffbe952bf55ee0ae740bc7374079759663e2a26a276869615` |

The archive is the C that ceesafec makes of itself, with its runtime: a C
compiler builds the compiler from it, with no ceesafec. CeeSafe's release
makes its own binaries from it and checks that each makes the same C again.
`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). The digest is the file's as fetched on
2026-12-24.

The version is the one that builds CosmoOS (`CEESAFEC_VERSION` in
`scripts/cee-gen.py`), so that what the package makes of the kernel's
sources is what the build makes. The two move together: `make test-ports`,
step e, compares them.

## The build (`ceesafec.mk`)

BusyBox's `cc` wrapper (a static link) with the flags of the archive's own
README. One file is the compiler, 50 MB of C, which takes clang about two
minutes and 1.6 GB of memory.

`include/linux/vm_sockets.h` is the one Linux header without which the
runtime does not compile: the address of a virtio socket. musl has no
kernel headers. The package installs it too, since the runtime is compiled
into every program that ceesafec builds.

## The package (`package`)

`/usr/bin/ceesafec`, mode 0755, and `/usr/include/linux/vm_sockets.h`. The
compiler's licence is the GPL, version 2 only; the runtime it puts into a
program has the Classpath exception, so the program's licence is its
author's. The source is the archive above, unchanged.

A program is built as a Linux program with musl, as `cc` builds C.
CeeSafe's own profile for CosmoOS's native library is not what this makes;
nor does it make kernel modules by itself: `ceesafec build --profile
freestanding --kernel cosmoos --emit c` gives their C.

## Tests

`tests/ceesafeport/check.sh`, in `make SELFTEST=0 test-ports` (step e,
`docs/pkg/testing.md`).
