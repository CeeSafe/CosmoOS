# The long run: the report (2026-12-23)

Branch `soak-test`. Roadmap 1.3 K3 asks for a system that works for 72
hours with lockdep on. Nothing ran for longer than a boot test's minutes, so
nothing would have shown what is kept a little at a time.

## What it is

`make SELFTEST=0 test-soak SOAK_MINUTES=60` (`tests/boot/soak_test.py`,
`tests/soak/round.sh`; `docs/userland/testing.md` has what a round does).
A round ends quiet and reports the memory in use that is not cache, and the
processes. The run fails on a round's own checks, on trouble in the kernel's
log, on a command that does not answer, and on memory or processes kept.

The bound compares rounds with rounds: the least memory in use in the last
third against the most in the first, 1 MiB apart. A single round that ends
with more in use, because something was still running, does not fail a run,
and a leak does as soon as it is larger than that spread.

## What it does not do

- The 72 hours are not run. They need a machine for three days for each
  architecture, best one with KVM or HVF.
- It is not in CI, whose jobs end after hours.

## Tests

- `test_soak_verdict` (host): the arithmetic on made-up rounds, with a leak,
  without one, with a spike, and with a process kept.
- `test_quiesce`'s `online-late` (host) no longer ends before its threads have
  started on a busy machine (docs/testing/flakes.md).

## The first runs

Under QEMU's emulation on a shared machine, debug builds, 2026-12-24:

| | x86-64 | AArch64 |
|---|---|---|
| Time | 30 minutes | 30 minutes |
| Rounds | 8 | 4 |
| Logins over ssh | 972 | 876 |
| Failed checks | 0 | 0 |
| Pages in use and not cache, round by round | 2029, 2047, 2038, 2035, 2053, 2042, 2055, 2041 | 1731, 1799, 1760, 1757 |
| Processes after each | 15 | 15 |

A round is slower the busier the host is, which ran other tests beside them.
The first runs found mistakes in the round's own script, none in the system.

## Validation

| Check | Result |
|---|---|
| `make SELFTEST=0 test-soak SOAK_MINUTES=30`, both architectures | pass, above |
| `make host-test`, with the sanitizers | pass |
| `make test QEMU_SMP=4`, x86-64 | pass, 209.7 s |
| Both architectures built | pass |

The kernel is the one of the branch below; this one adds a test.
