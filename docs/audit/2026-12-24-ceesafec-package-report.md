# The CeeSafe compiler as a package: the report (2026-12-24)

Branch `ceesafec-package`. CosmoOS's kernel is written in CeeSafe, and nothing on
CosmoOS could compile it: the system had a C compiler and, since `make-package`, make.

## What changed

- `ports/ceesafec`: ceesafec 0.95.69, `pkg install ceesafec`, the version that builds
  CosmoOS. It is built from the C that the compiler makes of itself, which CeeSafe's
  release has as an archive, and needs no other tool than a C compiler.
- TinyCC, one patch: gcc's atomics by value (`__atomic_load_n` and the rest) without a
  header. CeeSafe's runtime, which goes into every program, uses them.

With that, on the system:

- A CeeSafe program with threads, locks, and a server and clients as tasks is built and
  runs.
- ceesafec makes of CosmoOS's own sources the same C, byte for byte, as on the machine
  that built the system.
- `cc` builds the compiler from its C, and that one makes the same C again.

What building CosmoOS on itself still needs: a C compiler and an assembler that take the
kernel's C and its assembly files, which TinyCC does not (clang's attributes, inline
assembly's constraints, link-time relocations), lld, and Python for the build's scripts,
which is a package.

**To do before a release:** put the archive in this repository's `pinned-sources`
release, as the other ports' are.

## Tests

`make SELFTEST=0 test-ports`, step e (`tests/ceesafeport/check.sh`,
`docs/pkg/testing.md`).

On an x86-64 Linux machine, with the package's own program and with one that TinyCC built
from the same C: each made of CeeSafe's sources at `v0.95.69` the C that is in the
archive, every file the same.

`tools/tcc-write-errors-probe.py` has TinyCC write an object to a device that is always full, for each
architecture: it fails and says why, and with `--old`, without the patch, it says nothing.

TinyCC's own tests found that the first form of `atomic-n.patch` kept `stdatomic.h` from being
included (`make test-selfhost` in CI). It names the fence in another way since, and they pass.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 311.4 s, ARM64 383.7 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-ports` on both architectures.
- The analyser has nothing new to say on either architecture.
