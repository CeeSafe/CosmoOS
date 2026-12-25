# A killed process says so

2026-12-25, branch `kill-status`. Backlog SMP-9.

## Before and after

Before: a process that a signal ended was told, very rarely, as one that had ended by
itself with status 0. Whoever waits for it took a killed program for a successful one:
a shell's `&&` went on, and a service that had crashed counted as finished. It needs a
process that is running on another CPU at the moment of the signal. CI found it on
2026-12-25, when one of the 20 children that `lxtrace` kills came back with status 0.

After: the status is always 128 and the signal's number, as the kernel's pages say.

## The fault

Four places end a process by a signal: `process_kill`, a SIGKILL, a signal whose
default is to end, and one that a thread stops blocking. Each held the process's
lock, and wrote `kill_sig` and then `exit_status`. The threads of the process look at
`kill_sig` without the lock when they go back to user mode, and end the process with
`exit_status`. One that looked between the two writes found the status of a process
that had not ended, which is 0. AArch64 may also show the two writes to another CPU
in either order.

## How it is done

The four places call one function, `process_doom_locked`. It writes the status, and
then `kill_sig` with a release. The readers' acquire was there already.

## Tests

- `tools/kill-status-probe.py`: 1 ms between the two writes. `lxtrace` passes; with
  `--old`, which has them in the old order, it fails where CI's did.
- `lxtrace`, part `stranger`, as before: 20 children killed while they run.
- `tools/listener-close-probe.py --arch aarch64` started an x86-64 machine; it starts an AArch64 one now, as this probe does.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 188.0 s, ARM64 234.9 s. `make host-test` passes.
- `tools/kill-status-probe.py`, on both architectures: `lxtrace` passes, and with `--old` it fails at the line where CI's did.
- The analyser has nothing new to say on either architecture.
