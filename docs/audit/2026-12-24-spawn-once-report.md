# A spawn request is read once: the report (2026-12-24)

Branch `spawn-once`. Backlog SEC-14, found by the review of 2026-11-11.

## The defect

`SYS_spawn` copied the first 64 bytes of its request, checked the flags in them, and
from those decided how long the request is. When it was longer it copied the whole
request again, the flags with it, and used the second copy's. A second thread of the
caller's could write other flags in between, and `process_spawn` was then told of
combinations that the checks refuse: a new session with another group, the foreground
for a child with no group of its own, or flags that do not exist, which are ignored.

No harm is known from it: each privilege is asked for later, from the same copy. But a
check that does not hold for what is used is no check.

## The fix

The second copy begins where the first ended (`kernel/syscall/procs.cee`).

## Tests

- `test_spawn_request` (host): the caller's memory changes after every read of it. For
  each pair of flag sets out of 128, the child is made with the set that was checked, a
  refused set makes none, and each byte is read once. The older structs' sizes: nothing
  past them is read.
- `tools/spawn-request-probe.py`: that test with the fix, and with `--old`, where it fails.

The other calls that take a structure were read. Two read something twice, the family of a
socket's address and `sendmsg`'s vector, and both check the second copy, which is the one
they use.

## Validation

- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (212.8 s) and ARM64 (241.4 s).
- `make host-test`; `check-docs`; the C line count against `main` and v1.1.3: pass.
