# Memory moves a word at a time

2026-12-26, branch `word-copies`. Backlog MEM-17.

## Before and after

`kernel/core/string.c` copied and cleared one byte at a time since the kernel's first
phase, "until a measurement". The measurement, with the kernel's own flags on an x86-64
machine:

| | Before | After |
|---|---|---|
| copy a page of 4,096 bytes | 791 ns | 94 ns |
| clear a page | 737 ns | 91 ns |
| copy 1,448 bytes to an address that is not aligned like the source | 278 ns | 40 ns |
| copy 24 bytes | 5 ns | 5 ns |
| copy 7 bytes | 7 ns | 9 ns |

Every new page of a program is cleared, and every page read from a file or copied after a
fork goes through the same functions.
A whole boot with all of its self-tests is hardly shorter, 268 s instead of 279 on x86-64 beside
other work: most of it is waiting.

## How it is done

Bytes until the destination is aligned, words, and bytes for the rest. AArch64 moves words
only when both ends are aligned alike: an unaligned access faults there while the MMU is
off, early in the boot, and on memory of devices. The kernel does not use vector registers.

## Tests

`tests/host/test_string.c`: each length to 72 at each alignment of both ends, each overlap
to 24 bytes either way, and long ones at random, against byte loops, with what lies around
checked. It runs both architectures' variants, with AArch64's under the sanitizer that
reports an unaligned word. Eight faults put in on purpose were each noticed.
- Whole boots with four CPUs under QEMU: x86-64 267.8 s, ARM64 320.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`.
- The analyser has nothing new to say on either architecture.

## Gaps

- On AArch64 a copy between ends that are aligned differently still goes by bytes.
- The loader has byte loops of its own (`boot/uefi/string.c`), and most of what it copies
  the firmware reads into place.
