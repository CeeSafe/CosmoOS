# TEST-33: process-user's hang bound, 2026-12-09

`process-user` (`kernel/process/proctest.c`, `run_module_hooked`) runs
init's userland self-test and fails it if the run takes 15 s or more, a
bound meant to catch a hang, not slowness. It now fails on slower TCG
hosts and loaded ones: the Mac mini's AArch64 `test-chaos` and
`test-harness-retry` (17.3 s and 17.4 s, twice in two days of matrix
runs), the laptop and the Xeon in TEST-33 (19-22 s), and the Mac's own x86
QEMU under load (19.2 s).

## What the runs show

Nothing hangs. In the failing AArch64 runs init's self-test prints all 15
sections and `USERTEST: PASS` and exits 0; its sections alone take
15.1 s (`mmap` 3.6 s, `unix` 2.8 s, `svc` 2.6 s with its real restart
backoffs, `proc` 1.8 s, `fifo` 1.4 s), and making and reaping the
process the other 2 s. The bound dates from September (#44, #224); the
suite has grown past it on these hosts.

A failed check also leaked the process's reference: `CHECK` returned
before `process_put`, so the runner then reported `process-user left pid
41 'init' (state 2, 1 references, 0 threads)`.

## What changed

| Change | Where |
|---|---|
| The bound is 60 s: three to four times the suite on the slowest host measured, still a hang; the boot harness's own timeout is longer | `kernel/process/proctest.c` |
| Its budget is 60 s too: the runner arms the hang watchdog at a test's budget and the boot harness fails a test over it, so the 20 s budget was the next limit a slow host hit (docs/verification/design.md, "Per-test timing") | `kernel/core/selftest.c` |
| The process's reference is dropped before the check, so a slow run fails alone | `kernel/process/proctest.c` |
| TEST-33's `process-user` half marked done (`signal-async` stays open) | `docs/backlog.md` |

Same number of C lines (`scripts/cee-share.py --gate origin/main`).

## Tests

| Check | Where | Result |
|---|---|---|
| `make ARCH=aarch64 test` at 37b5314f (the bound): `process-user ... ok (17560 ms)`, the suite 17.3 s, a run the 15 s bound failed | laptop (i7-4700HQ, WSL, QEMU TCG) | process-user PASS; `signal-async` FAIL (TEST-33's other half, as on main there) |
| The same at 3f3f1a3d (and the budget): `budgets ... process-user=60000`, `process-user ... ok (16711 ms)` | laptop | process-user PASS; `signal-async` FAIL as above |
| `scripts/matrix.sh` (29 targets) at 37b5314f | mini, Debian | 28 PASS; `test-harness-retry-aarch64` failed on `signal-async` (TEST-33's other half), `process-user` ok there (14.5 s); `test-chaos-aarch64`, which failed on `process-user` twice before, PASS |
| `test-harness-retry-aarch64` again at 3f3f1a3d: `budgets ... process-user=60000`, `process-user ... ok (14430 ms)` | mini | PASS (531) |
| `scripts/cee-share.py --gate origin/main` | Mac | PASS |

## Not done

- A bound on progress rather than the total (init prints a line per
  section; a section that does not finish within a bound would say "stuck"
  whatever the host's speed) is the better test of a hang; the constant
  is the small fix.
- TEST-33's `signal-async` half.
