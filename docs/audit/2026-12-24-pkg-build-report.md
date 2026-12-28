# Packages built on the system: the report (2026-12-24)

Branch `pkg-build`. Every package came from the project's build machine: with a compiler,
make and the CeeSafe compiler on CosmoOS there was still no way to turn a program's source
into a package there. This is the first sentence of roadmap 1.2 A3's acceptance.

## What changed

- `pkg build NAME|DIR` makes a package from a port's recipe, and `pkg keygen` the key it is
  signed with (`docs/pkg/design.md`, "Built on the system"). A recipe names its sources by
  address and SHA-256, patches, a build and a test script, and the files that the package
  takes.
- The order is: the recipe, the packages it needs, each source's SHA-256, and only then
  anything of the port's.
- Everything of the port's runs as the user `pkgbuild` without privileges. Its processes are
  ended before its files are taken, and they are read as that user.
- `pkgpack` (`userland/system/pkgpack.cee`), whole in CeeSafe with an Ed25519 signer, makes
  the package: the same bytes as `tools/pkgbuild.py` for the same files.
- The `ports` package: hello, the fortunes, fortune, libdemo, zlib and sqlite.
- `pkg`'s commands are a table where there were three lists of names.

## What it does not do

- A build sees the system's processes, the network and every file that any user may read
  (PKG-7). Containing it further wants namespaces that a build can use.
- Another system's build of the same recipe is not promised to give the same bytes.
- The rest of A3, libraries with versions and a resolver over them, is PKG-6.
- TinyCC is the compiler: C, without C++.

## Tests

- `make SELFTEST=0 test-ports`, step p.
- `tests/host/test_pkgpack.py`, with the sanitizers: the packer against `pkgbuild.py`, what
  it refuses, and damaged libraries. `tests/host/test_ports_tree.py`: the recipes' pins.

The first run found VFS-16 (`exists-first`): `mkdir -p` failed for a user who is not root.

## Review

GitHub's reviewer found four faults, all right: a recipe whose prefix is `/` was refused; a
port with `program:` and no `build:` had its test skipped, which now follows the programs;
`= 1.0.0` did not take version 1.0, as `pkg` does; and a change of `pkg/build.sh` alone did not
remake the boot archive. Step p has a port for each of the first three.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 292 s, ARM64 287 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-ports` on both architectures, and `make test-selfhost` on both.
- The analyser has nothing new to say on either architecture.
