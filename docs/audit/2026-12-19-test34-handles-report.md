# TEST-34: the self-tests probe the 1024-handle bound, 2026-12-19

Since #584 (`handles-grow`) let a process's handle table grow from 64
slots to `HANDLE_TABLE_MAX` (1024), main has been red: two self-tests
still probed the old bound of 64, and no boot printed `SELFTEST: PASS`.

## The cause

| Test | What it expected | What happens since #584 |
|---|---|---|
| `objects` (`kernel/process/proctest.c:104`) | `handle_install_at` at slot 99 is `-EBADF` | slot 99 is in range: the table grows and the install succeeds |
| init's suite (`userland/init/init.c:606`, run by `process-user`) | `dup2(d, 64)` is `EINVAL` | `sys_dup` refuses only a target at 1024 or more, so the call succeeds and the suite stops there |

## Scope and baseline

Branch `test34-handles` from main at `9957dbaa` (#591).

## What changed

| Change | Where |
|---|---|
| The out-of-range install is at `HANDLE_TABLE_MAX` | `kernel/process/proctest.c` |
| The out-of-range `dup2` target is 1024 | `userland/init/init.c` |

One line in each file; no code outside the tests changed.

## Tests

On the mini. The full matrix was not run; the owner asked for targeted
runs on Hyper-V instead.

| Run | Result |
|---|---|
| Self-tests at `54b594cf`, Hyper-V (VMX), `tools/hyperv-vmx-run.sh` | `SELFTEST: PASS`, 541 ok, none failed; `objects`, `process-user` and `sched-restore-loop` ok; backend VMX, 24 `hv-*` and the `asid-*` tests ok, PCID on |
| main at `691a4180` and `fabc9f1f`, the same (from the 2026-12-17 CR2 report) | 498 ok; `objects` fails and the user suite stops at `dup2(d, 64)` |

`sched-restore-loop`, which failed once in #591's mini run, passed here
(100 runs of 32).

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- AArch64 and QEMU (SVM) were not booted: both tests are
  architecture-independent and the change touches only their constants.

## Follow-up: the Linux suite (`test34-lxtest`)

QEMU's `make test`, which the Hyper-V run above does not cover, still
failed after #592: `tests/linux/lxtest.c` expected `getrlimit
(RLIMIT_NOFILE)` to report 64, and set the limit back to 64 after lowering
it to 8. `LINUXTEST` failed, and `SHTEST` with it, since `rc.test` runs
the Linux suite as one of its checks (`|| FAILS=1`). The test now expects
1024 and restores 1024.

| Run | Result |
|---|---|
| `make ARCH=x86_64 BUILD=debug QEMU_SMP=2 test` on main, `1005b10c` | `SELFTEST: PASS` (541); `LINUXTEST: FAIL` (`rlim_cur == 64`, got 1024); `SHTEST: FAIL 1` |
| The same at `86a2089d` (this change) | `boot-test: PASS` |
