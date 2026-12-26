# Page tables of their own for programs, against Meltdown

2026-12-24, branch `page-isolation`. Backlog SEC-16 narrowed, SEC-20 opened.

## Before and after

Before: on an Intel processor without `RDCL_NO`, which is most of those sold before
2019, any program could read all of memory: the kernel was mapped while it ran, and that
processor lets a load go ahead of the check. The boot log said so, as a warning.

After: on those processors a program runs with page tables in which the kernel is not,
but for the few pages a trap and a system call need before they have the kernel's. On
every other processor nothing changes: the entries are the ones there were.

## How it is done

[The policy page, "Page tables of their own"](../kernel/security/speculation.md): two
top-level tables side by side for each space, one bit of CR3 between them, one page of
each CPU for what the processor itself reads, and a second set of entries made by the
same macros as the first.

## Validation

- `test_spec`: which processors get it, of 13, and over 200,000 random combinations.
- The self-test `user-tables`: a program's table has the entries' pages and no other of
  the kernel's half, looked at page by page; programs were using it, on every CPU that
  noted how it was entered.
- `make test-guard` on x86-64 runs that way: its emulated processor has a maker
  the kernel does not know, and that is read as Intel's would be.

- Whole boots with four CPUs under QEMU: x86-64 281.1 s, ARM64 349.9 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on both processors: `make test-guard` and `make test-smp2`; and `make host-test`, with every fuzz target for 1,000 runs.
- The analyser has nothing new to say on either architecture.

## Found by the checks

`lxdgram` failed once on CI, on ARM64: `SO_ERROR` told an error that the program had just read
from the error queue (`IP_RECVERR`). `udp_error_notify` put the record in the queue, which makes
the socket ready, and set the socket's pending error only after it had let go of the lock. A
program on another CPU could take the record in between. Both are written under the lock now, the
error first, and a reader takes the record and forgets the error under it too (NET-39,
`sock_note_error`, `udp_recv_error`). `test_udp` checks the order, and fails with the old one.
`tools/error-order-probe.py` makes the moment 5 ms long: with `--old`, `lxdgram` fails each time.

## Gaps

- No processor that has the fault has run it, and no published attack was tried: QEMU's
  emulation has no such loads.
- Each entry empties the TLB (SEC-20). What that costs is not measured.
- Cortex-A75 has the same fault and nothing yet (SEC-16).
