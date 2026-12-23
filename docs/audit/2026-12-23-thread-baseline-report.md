# A self-test's count of threads, 2026-12-23

Backlog TEST-18, open since October: six sightings in `docs/testing/flakes.md`,
five of `sched-restore-loop` and one of `mutex`, on both architectures, each
"N threads after 200 ms, expected N + 1" with only the boot's own threads left.

## Finding

These self-tests read `thread_count()` first and wait at their end for it to
come back. `thread_join` returns when the thread has completed `exited`; the
thread then switches away for the last time, and the reaper frees it. Until
then it is counted. A test that starts in that window counts the thread the
test before it joined, and then waits for a number the machine never returns
to. `sched-restore-loop` follows `irqrestore-bench`, whose last act is to join
a thread on each CPU, and `mutex` follows `wait-timeout`, which joins one.

It was rare because the count goes past the wrong number on its way down, while
the reaper frees the test's own threads, and a look at that moment is content.
The test failed when they were all gone by its first look.

The notes had it as a thread from elsewhere that exited meanwhile. The dump
could not say: it lists the threads that are left, and the one that made the
difference had gone.

## What changed

- `thread_exit` counts itself before it completes `exited`. The count used to
  start when the scheduler handed the thread to the reaper, which left out a
  thread that was joined and had not switched away yet.
- The runner waits for `thread_reaper_idle()`, 2 s at most, before each test.
- `threads_settle` starts its 200 ms when the reaper has nothing left, 5 s at
  most: `mutex-wake-bench` joins about 3,000 threads, and on a busy host 1,304
  of them were still to be freed 200 ms later.

A test that leaks a thread still fails: a thread that has not exited is no
business of the reaper's.

## Proof

`tools/selftest-thread-baseline-probe.py` makes the reaper take 20 ms over the
thread `wait-timeout` joins, and `threads_settle` look 100 ms later, in a debug
boot on four CPUs:

| | `mutex` |
|---|---|
| `--old`, x86-64 and AArch64 | fails: 18 threads after 200 ms, expected 19 |
| fixed, x86-64 and AArch64 | ok |

## Validation

On an x86-64 Linux host, QEMU's TCG, 2026-12-23:

- Both architectures build. `make host-test`: passed.
- `make test-smp4`: passed on both.
- `make test-chaos`: passed on x86-64. On AArch64 the first run passed every
  self-test and then crashed as a guest started; the second passed, and so did
  300 repeats of that moment. It is in `docs/testing/flakes.md` with what it
  showed, not attributed.
- The probe above, four boots.
- `make check-docs`, and `scripts/cee-share.py --gate` against `f3364261` and
  `origin/main`: passed.
