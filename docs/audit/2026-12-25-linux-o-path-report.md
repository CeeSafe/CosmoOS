# Directories that are only passed through (`O_PATH`)

2026-12-25, branch `linux-o-path`. Backlog LX-47. Asked for by the owner; not a
roadmap milestone.

## Before and after

Before: `open` answered `EINVAL` to `O_PATH`. A program that follows no symbolic
link opens each directory of a path by itself, with that flag, and failed at `/`.
ceessh's rsync does, through CeeSafe's library.

After: a directory can be opened so, as on Linux. The files in it are reached
through it; it cannot be read or listed.

## Finding

The [ceessh 0.1.5 report](2026-12-25-ceessh-0.1.5-report.md) gave another cause:
that CeeSafe's library lists a folder it has opened with `O_PATH`. That is a fault,
and ceesafec 0.95.124 mends it. But ceessh made with 0.95.124 failed here at the
same place and with the same error. `openFlags` refused each flag it did not know,
and `O_PATH` was one, so the walk ended at its first step. The build that had worked
in that report's trial opened the directories with `O_RDONLY`.

## How it is done

With `O_DIRECTORY`, `openFlags` turns `O_PATH` into `COSMO_O_PATH`, which the native
`open` refuses. The open then asks for no permission on the directory itself, so
nothing may read through the file: `file_pread` and `file_readdir_as` say `-EBADF`
(VFS V41), and so do the calls on the descriptor itself. The `*at` calls, `fchdir`,
`fstat`, `dup` and `fcntl` take it. `docs/compat/linux/design.md` has the rest.

## Tests

- `lxpath`, in every boot test: a walk from the root, what is refused on such a
  descriptor, and as another user a directory that may be passed through but not
  read. It was written from Linux 6.18's answers and passes there, on ARM64 and, as
  an x86-64 program, under emulation.
- `test_linux`: the flags; the recorded digest is the same.
- `tools/o-path-probe.py`: passes on both architectures, and `--old` shows the first
  open refused.
- Not committed: `make test-ports` with ceessh made with ceesafec 0.95.124 and its
  rsync turned on. rsync 3.5.1 and macOS's openrsync each copied a tree up and back
  three times, with changes, `--delete` and `-z` between, and it was the same each
  time, on both architectures. Without this change it fails at the first upload.

## Validation

On the developer's Mac (QEMU, TCG), on `main` at a0e7e082. `tests/linux/lxmsg.c` had to
be built with `-Wunterminated-string-initialization` not an error (Apple clang
21.0.0).

| Run | Result |
|---|---|
| `make test` with 4, 2 and 1 CPUs, AArch64 and x86-64 | PASS |
| `make BUILD=release test`, AArch64 and x86-64 | PASS |
| `make SELFTEST=0 test-ports`, AArch64 and x86-64, with the trial above | PASS |
| `make cee-check`, `make check-docs`, `make check-secrets` | PASS |
| `test_linux` | PASS |
| `scripts/cee-share.py --gate origin/main` | PASS, after CI had refused the first version |
| `make analyze` | **no verdict**: there is no reviewed baseline for this Mac's compiler. Held to the one for the build of Apple clang before it, 16 findings are new, none in a file changed here |
| The rest of `make host-test` | **not run**: it does not build on macOS (backlog TEST-37) |
| `make fuzz`, `test-smp2`, `test-chaos`, `test-harness-retry` | **not run** |

Branch CI has to show the rest.

CI's `cee-share` refused the first version: the two flags are a new line of C each, in
`kernel/` and in `compat/`. They are offset by what nothing used any more:
`USER_INTERP_BASE` in `process.h` (unused since M5) and a heading in `linux_abi.h`
with nothing under it.

The first `test-ports` run on ARM64 failed in its tmux stage ("no line matching
`^tmux-gone=1$`"): the typed command was echoed and lost, which is backlog USR-18
(#693). The second passed.

## Gaps

- `O_PATH` without `O_DIRECTORY` is `EINVAL`: a descriptor of a file, a device or a
  link that is not opened.
- `fchownat` with `AT_EMPTY_PATH` is `EBADF` for such a descriptor. Linux takes it.
- There is no `openat2`.
- The `ceessh` package's rsync still does not work: 0.1.5 was made with an earlier
  ceesafec.
