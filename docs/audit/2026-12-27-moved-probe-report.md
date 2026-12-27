# A probe that was moved says nothing of its placement

2026-12-27, branch `moved-probe`, on `sound`. Backlog TEST-44.

## Before and after

Before: under `make test-chaos` the self-test `sched-load` could fail with "placement chose a CPU
that was already running a thread over an idle one", though placement had not. After: it judges
placement only when no thread was moved.

## The fault

CI showed it twice in seven weeks, on branches that don't touch the scheduler. The test keeps one processor busy, makes as many
threads as there are processors, and wants none of them on the busy one. Each thread says where it runs. It
is placed first and runs a moment later, and in that moment the chaos migrator may
send it elsewhere, to the busy processor too.

The [flakes' list](../testing/flakes.md) had named this as a candidate in November.

## The fix

The test reads the scheduler's count of moves before and after a batch of threads. When it has
changed, the batch says nothing, and another is made, 50 at most. If each of them had a move, the test says so and
doesn't judge. Only the test has changed.

## Tests

- By hand, x86-64 with four CPUs: `test-chaos` with a migrator that moves at every tick and not at every
  fourth, and the test 3000 times in one boot. The old one fails 3 times, the new one never.
- By hand: with a placement that reads the ready list alone, as before the load was counted, the
  new test fails 20 times in 20 in a usual debug boot, and once in 20 under that migrator.
- CI runs `test-chaos` on both architectures.

## Gaps

- None known.
