# The guide test shows a dead session's last words

2026-12-27, branch `guide-last-words`, on `late-root`. Backlog TEST-45, which stays open.

## Before and after

Before: when a virtual machine of the guide test ended before its prompt, the test said so and gave its
exit status. What the machine had printed was in a file of the run's alone. After: the message ends
with the session's last 30 lines.

## Why

CI's guide test on AArch64 failed once with status 35 at the first start of an installed disk: a panic, or init's
end. The job's log didn't say which. The [flakes' list](../testing/flakes.md) tells what was tried to see it again.
The end itself is not explained and not fixed here.

`tests/boot/install_test.py` has done the same for its own machines since 2026-12-26.

## Tests

- `tests/host/test_run_guide.py`: a session that says 41 lines and ends with status 35 fails with the
  last 30 of them, the panic's among them, and not with the first 11.
