# The guide test shows a dead session's last words

2026-12-27, branch `guide-last-words`, on `late-root`. Backlog TEST-45, which stayed open (its cause was found on 2026-12-28: `2026-12-28-pipe-close-report.md`).

## Before and after

Before: when a virtual machine of the guide test ended before its prompt, the test said so and gave its
exit status. What the machine had printed was in a file of the run's alone. After: the message ends
with the session's last 30 lines. The tests that start an installed system do the same when a line they want
isn't there: they show the last 150 lines they looked at.

## Why

CI's guide test on AArch64 failed once with status 35 at the first start of an installed disk: a panic, or init's
end. The job's log didn't say which. The [flakes' list](../testing/flakes.md) tells what was tried to see it again.
The end itself is not explained and not fixed here.

The same day the fsck test on x86-64 missed the line that says what the root's check found, on another branch, and its
log had no more than that. `tests/boot/install_test.py` has shown the last lines of a machine that ends or is late since
2026-12-26; a machine that went on, but said something else, was left.

## Tests

- `tests/host/test_run_guide.py`: a session that says 41 lines and ends with status 35 fails with the
  last 30 of them, the panic's among them, and not with the first 11.
- `tests/boot/test_boot_deadline.py`: a line that isn't there is told with the last 150 of 201 lines, and not
  with the one before.
