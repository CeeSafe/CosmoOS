# Tracing: ptrace

2026-12-23, branch `linux-ptrace`.

## Before and after

| | Before | After |
|---|---|---|
| `ptrace(2)`, so `strace` and `gdb` | `-ENOSYS` | a thread is watched and changed: its calls, signals, registers and memory, breakpoints, single steps, the processes and threads it makes |
| `process_vm_readv`, `process_vm_writev` | `-ENOSYS` | of a stopped thread the caller traces, or itself |
| A stop signal (`SIGTSTP`) that was blocked when it came | ended the process when it was unblocked | stops it |

## How it is done

A traced thread stops itself, at places it reaches anyway, and does what the
tracer asks of its memory and vector registers before it goes on
([design](../kernel/process/design.md#tracing)). So no code here reads
another address space, and a page of code a breakpoint is written into is a
copy of that process's own, at the protection it had.

On x86-64 a single step's exception arrives on a stack of its own, where
nothing may be delivered, so the program would have run on until the next
tick. One from user mode now moves to the thread's kernel stack first and
returns like any other ([I-ARCH-7](../kernel/arch/invariants.md)).

`kernel/io/eventfd.c` is CeeSafe now (`eventfd.cee`), unchanged in what it
does: the hooks above are C in C files, and a change may not add to the C
still to be converted.

## How it holds to Linux

`lxtrace` was written against a Linux 6.18 kernel and runs there unchanged:
eight parts, with every status word, order of stops and refusal asserted
([testing](../compat/linux/testing.md)).

Ubuntu 24.04's own strace and gdb run on a release system, x86-64:

- strace: one program, its children and threads (`-f`), counts (`-c`),
  `--seccomp-bpf`, and a running program (`-p`).
- gdb: breakpoints by function in one thread and in three, `stepi`, `next`,
  `finish`, the callers, lines and variables, a function called by hand, a
  watched variable (by stepping), a crash at its line, and a running program.

gdb is what found four faults the test had not: a breakpoint refused in a
program's own code, a step that ran on, a breakpoint's `SIGTRAP` without
Linux's code, and a stop at a page fault that halted the kernel. `lxtrace`
holds each now. A repeat of the tests found a fifth: a thread that was seized
or attached between its making and its first instruction stopped, as one that
inherits its trace does, and nobody had asked for that.

## Where it differs

- No hardware breakpoints or watchpoints (backlog LX-40).
- No `/proc/<pid>/task` and `/proc/<pid>/mem` (backlog LX-41): gdb says so and
  does without the second; without the first, a gdb that attaches to a
  running program sees one of its threads.
- Any thread of the tracer may ask, and `process_vm_readv` is for stopped
  threads the caller traces.
- A call cut short shows `-EINTR`, not Linux's internal numbers.
- Only Linux programs trace, and only Linux programs are traced.

## Tests

- Whole boots with four CPUs under QEMU: x86-64 194.9 s, ARM64 244.5 s. `make host-test` passes.
- The analyser has nothing new to say on either architecture.
