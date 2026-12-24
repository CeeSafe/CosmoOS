# Signals and process domains: the report (2026-12-24)

Branch `domain-signals`. Found while reading `kill` for the Linux personality.

## The defect (SEC-21)

A process domain confines a service: it sees only its own domain's processes and may
signal only them (`docs/kernel/security/design.md`, "Process domains"; `domain = yes` in a
service's file). The native `kill` keeps that. The Linux personality's `kill`, `tgkill` and
`tkill` asked whether the credentials allow the signal and never for the domain, so a Linux
program in a domain could end any process of its own user outside it, and with the
privilege to signal others, anyone's but init. `capget` read their privileges, and
`sched_getaffinity` and the other scheduler calls said which pids are in use.

Groups had the same hole: `kill(-pgid)` goes by the same function for each member.

## What changed

`compat/linux/sigcalls.cee` has `lx_process_lookup`, which finds no process outside the
caller's domain, and every Linux call that takes another process's number asks it: the
three that signal, `capget`, `sched_getaffinity` and the scheduler's (`lxproc.cee`,
`lxmore.cee`). To the caller it is `ESRCH`, as for a native program. The others were read:
`/proc`, `getpgid`, `getsid`, `setpgid` and `setpriority` already went by the domain, and
`wait4` finds only the caller's children.

Domain 0, where the system boots, still signals everything it may.

## Tests

- init's domain check, in every debug boot, asks by the Linux call too.
- `tools/domain-signals-probe.py`: that boot with the fix, and with `--old`.

## Validation

- `tools/domain-signals-probe.py` on both architectures: with `--old` the Linux program's
  signal reaches outside its domain; with the fix it is `ESRCH`.
- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (195.8 s) and ARM64 (237.1 s). An earlier x86-64 boot met LX-25
  (`dead-threads`), a fault of its own that is fixed below this branch.
- `make host-test`; `check-docs`; the C line count against `main` and v1.1.3: pass.
