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

@@SOAK@@

@@VALIDATION@@
