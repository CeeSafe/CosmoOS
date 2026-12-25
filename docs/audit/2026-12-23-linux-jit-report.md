# Code that a program writes as it runs (2026-12-23)

Found by running Node 22 on the system: it started, ran JavaScript in V8's
interpreter, and aborted where V8 first compiled some.

## Finding

V8 asks `mprotect` for memory that is readable, writable and executable. Every
door refused that with `-EINVAL` (W^X, roadmap M5's decision 4). Java's compiler
asks for the same, and so does musl for a library with text relocations. A JIT
that writes first and then changes the protection was never affected.

The rule has two halves, and only one of them is about the hardware:

- no page is writable and executable at one moment (memory M13; on AArch64
  `SCTLR_EL1.WXN` makes it so);
- no program may ask.

## What changed

The first half stays, without an exception. The second is now for native
programs only. A Linux program is granted both, and each page is one or the
other by turns:
an instruction fetched from a page that is writable faults, and the page becomes
executable and read-only; a write to it faults, and it goes back. The design is
in [memory, section 9](../kernel/memory/design.md#9-writable-and-executable-by-turns-turncee),
the rule is M53, the code `kernel/memory/turn.cee`.

| | Before | After |
|---|---|---|
| Linux `mmap` or `mprotect` with `PROT_WRITE` and `PROT_EXEC` | `EINVAL`, and a line in the log | granted, by turns |
| The same from a native program | `EINVAL` | `EINVAL` |
| A program image with such a segment, or with an executable stack | refused | refused |
| A program's own text made writable | `EINVAL` | `EACCES`: its pages are the file's |

This is a change of policy, not only of mechanism. A Linux program that asks for
such memory gives up what the refusal protected: a flaw in it that lets an
attacker write into that memory lets them run what they wrote, as on Linux.
Programs that do not ask are as they were.

Tests that held the refusal hold the grant instead (`lxtest`, `dynhello`,
`dltest`, `test-security`'s stage `aslr`), and `aslr-native` holds the refusal.

## Tests

- `lxjit`, in every boot test: code written and run over and over, by one
  thread while another runs the same page, across `fork`, in a private file
  mapping, in shared memory and by `read()`. Its last part writes the page it
  runs from, which only a page that is both would let it do; the boot test
  requires that it ends by `SIGSEGV`. It passes on Linux 6.18, but for that line.
- `test_turn` (host): no entry is ever both, every access goes on after two
  faults at most, and the bytes are made visible before each turn to run, over
  200,000 accesses in any order.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 191.9 s, ARM64 240.4 s. `make host-test` passes.
- The guide's pages pass against the release image on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- An instruction that writes the page it is in ends the program (`SIGSEGV`).
  On x86-64 one that lies across two pages and writes the second repeats until a
  signal ends it.
- A page whose code and data are both busy costs two faults for each change of
  turn. V8 and Java keep the two apart.
