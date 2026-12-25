# tmux, SQLite and Valkey as packages: the report (2026-12-23)

Branch `server-packages`. The network repository had OpenSSH, curl, git,
nano and ceessh. Real SQLite and Redis already ran on CosmoOS from their
Linux binaries, once file locks and `FIONBIO` were there; now they install
with `pkg`.

## What changed

- `ports/sqlite`: the `sqlite3` command, 3.55.0.
- `ports/valkey`: Valkey 9.2.2 with its command line and benchmark, a
  configuration that listens on 127.0.0.1 only, and a service that keeps no
  privilege. Valkey rather than Redis: it continues Redis 7.2 under the BSD
  licence, and Redis's clients work with it.
- `ports/tmux`: tmux 3.8a, with `ports/libevent` linked in.

All three are fetched from their projects' GitHub pages by version and
SHA-256, and linked statically against musl. **To do before a release:** put
the four archives in this repository's `pinned-sources` release, as the
other ports' are. The recipes name it as the second place to look.

On ARM64 Valkey reads `/proc/self/smaps` before it starts, to see whether
the kernel's fork loses the dirty mark of a page, and ended with status 1
because CosmoOS had no such file. It has now, with what of each region is
in memory; `docs/kernel-services/filesystem/procfs/design.md` has how.

## What they do not do

- Valkey has no TLS, which needs OpenSSL. musl's allocator serves in place
  of jemalloc, so it is slower and gives less memory back.
- `sqlite3` has no line editing.
- The digests were taken from the files as fetched. No signature was
  checked: Valkey's and SQLite's archives are made by GitHub from a tag.

## Tests

`make SELFTEST=0 test-ports`, on an installed system, has three new steps
(`docs/pkg/testing.md`, "test-ports").

- `make test-ports` passes on both architectures with every package. On ARM64 the first run stopped at
  `svc start valkey`: a program could not read the processor's counter there, which the branch below
  (`user-counter`) puts right. Its second run passes.
- Whole boots with four CPUs under QEMU: x86-64 252.1 s, ARM64 253.7 s.
- `make host-test` passes, and so does a sign-in over ssh to an installed system.
