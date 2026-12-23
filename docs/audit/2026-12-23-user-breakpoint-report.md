# A program's own breakpoint on AArch64, 2026-12-23

Found by the first AArch64 boot of later work (`ptrace`), whose test writes a
breakpoint into a program. The code is main's.

## Finding

One instruction, `brk #0`, in any program of any user stopped an AArch64
machine:

```text
KERNEL PANIC: unhandled exception 1024 (breakpoint)
trap 1024 (breakpoint) ESR=0x00000000f2000000 EC=0x3c
ELR=0000000000405aa4 SPSR=60000000 SP=00007ffc6d9613d0 EL0
```

`process_init` registers a handler for four kinds of exception (debug, divide
error, invalid opcode, general protection). It has none for a breakpoint: the
`breakpoint-trap` self-test registers its own there and requires the vector to
be free. So a program's breakpoint reaches `arch_trap_unhandled`. x86-64's
sends the signal Linux would for any exception from user mode; AArch64's
panicked for all.

`docs/kernel/process/design.md` had named the gap, for `int3`, since before
x86-64's was closed. The boot test's `trap` section was an empty function on
AArch64, so nothing there raised an exception from a native program.

A compiler emits `brk` for `__builtin_trap`, so a program that stopped itself
on purpose stopped the machine as well.

## What changed

- `process_user_trap` (`kernel/process/process.c`) sends an exception's signal
  to the thread that raised it; both architectures' `arch_trap_unhandled` and
  the registered handler call it.
- AArch64: a program's `brk` is `SIGTRAP` with the code of a breakpoint. The
  program counter stays at the instruction, as on Linux; the kernel's own
  `brk` still resumes after it.
- The kinds and their signals are one table where there were two lists.
- `init --selftest`'s `trap` section runs on both architectures: `ud`
  (`SIGILL`) and `bp` (`SIGTRAP`) on each, the others on x86-64 as before. Its
  line is required of every boot test.

An exception kind no handler claims other than this one, from user mode on
AArch64, does not exist: `classify` gives page fault, breakpoint, debug,
invalid opcode or general protection, and the other four have handlers.

## Proof

`tools/user-breakpoint-probe.py`, a debug boot with a program that runs the
one instruction:

| | |
|---|---|
| `--old`, AArch64 | the kernel panics in the `trap` section |
| `--old`, x86-64 | passes, as it did before |
| fixed, both | the program ends with status 133 (128 + `SIGTRAP`) and the boot goes on |

## Validation

Four processors, under TCG, debug builds:

| What | x86-64 | AArch64 |
|---|---|---|
| the whole boot test, fixed (the probe runs it) | PASS, 236.0 s | PASS, 260.1 s |
| the probe, `--old` | PASS | PASS (`KERNEL PANIC: unhandled exception 1024 (breakpoint)`) |

`test_usertest_sections` and `check-docs` pass, and `cee-share`'s gate against
`f3364261` and `origin/main`. Real hardware has not run it.
