# LX-4: dup2, dup3 and F_DUPFD are bounded by RLIMIT_NOFILE, 2026-12-19

The Linux personality's `dup2` and `dup3` took any target below the
handle table's size (1024), whatever the process's `RLIMIT_NOFILE`, and
`F_DUPFD` searched up to the table's size. Linux bounds handle numbers by
the limit: `dup2`/`dup3` to a target at or above it are `EBADF`, `F_DUPFD`
from a lowest slot at or above it (or negative, above it as unsigned) is
`EINVAL`, and its search stops below the limit (`EMFILE`).

## Scope and baseline

Branch `lx4-dup2-rlimit` from main at `a9cf62c0` (#597).

## What changed

| Change | Where |
|---|---|
| `nofileBound()`: the process's `RLIMIT_NOFILE`, at most `HANDLE_TABLE_MAX` | `compat/linux/lxname.cee` |
| `dupTo` (dup2, dup3): a target at or above it is `EBADF` | same |
| `F_DUPFD`, `F_DUPFD_CLOEXEC`: a lowest slot at or above it, or negative, is `EINVAL`; the search stops below it | same |
| lxtest, with the limit lowered to 8: `dup3` to 8 and to 1000 `EBADF`, `F_DUPFD` from 8 and from -1 `EINVAL`, `F_DUPFD` from 0 a slot below 8 | `tests/linux/lxtest.c` |

The native personality's `dup2` is unchanged: its limit is the table's
(init's self-test, TEST-34).

## Tests

On the mini.

| Run | Result |
|---|---|
| QEMU `make ARCH=x86_64 BUILD=debug QEMU_SMP=2 test`, lxtest's checks without the fix | `LINUXTEST: FAIL`: `dup3` to 8, to 1000, `F_DUPFD` from 8 |
| The same with the fix (`f54f3c8e`) | `boot-test: PASS`; `SELFTEST: PASS` (541), `LINUXTEST: PASS`, `SHTEST: PASS` |
| Hyper-V (VMX) self-tests | `SELFTEST: PASS` (541) |

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- The limit stays a count of handles for `open` and the like (`EMFILE`
  when as many are open), where Linux's is the lowest free number: with
  handles closed below a high one, the two differ. Not seen to matter.
- AArch64 was not booted.
